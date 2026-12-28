#include "server.hpp"
#include "common/protocol.hpp"
#include "queue.hpp"
#include "usage.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <sqlite3.h>
#include <string>
#include <string_view>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <vector>

int send_wol(const char *mac_address);
int store_output(const std::string &logs_dir, std::uint64_t job_id,
                 std::uint64_t offset, std::string_view bytes);
int read_log(const std::string &logs_dir, std::uint64_t job_id,
             std::uint64_t &offset, std::string &bytes);
int clear_log(const std::string &logs_dir, std::uint64_t job_id);
void delete_old_logs(sqlite3 *db, const std::string &logs_dir);
void notify(sqlite3 *db, const char *program, std::int64_t job_id);

using Clock = std::chrono::steady_clock;

constexpr size_t max_clients = 64;
// Short jobs dispatched for each normal job while both queues have jobs.
constexpr int short_weight = 3;
// How long Hutch waits to offer jobs that need the GPU after the worker found
// it in use.
constexpr std::chrono::seconds gpu_retry_interval{30};
// Room for what JobAssign and Status replies add to a job, so every queued job
// fits in both.
constexpr std::size_t max_job_size = max_payload - 128;
// Keeps a reason from the worker within that room.
constexpr std::size_t max_reason = 50;
// How often Hutch deletes old logs.
constexpr std::chrono::hours log_cleanup_interval{24};
// A client whose unsent replies pass this has stopped reading.
constexpr std::size_t max_outbox = 4 * max_payload;

struct Client {
  std::string buffer;
  Clock::time_point deadline;
  bool authenticated = false;
  bool worker = false;
  // request_id of a Wake whose reply is held until a worker registers or
  // refuses to suspend.
  std::optional<std::uint32_t> wake_request = std::nullopt;
  std::chrono::seconds wake_timeout{};
  // Frames the socket has not taken yet.
  std::string outbox{};
  // epoll watches EPOLLOUT while outbox has bytes.
  bool watching_out = false;

  std::chrono::seconds timeout(const Settings &settings) const {
    return worker ? settings.worker_timeout : settings.client_timeout;
  }
};

// A Sleep whose reply waits for the worker's answer to Suspend.
struct SleepRequest {
  int fd;
  std::uint32_t request_id;
  bool released_hold;
};

// A JobAssign the worker has not answered yet.
struct Assignment {
  std::uint32_t request_id;
  std::int64_t job_id;
};

struct Server {
  int epoll;
  int listener;
  std::string_view token;
  const char *wol_addr;
  sqlite3 *db;
  const Scripts &scripts;
  const std::string &logs_dir;
  const Settings &settings;
  std::unordered_map<int, Client> clients;
  int worker = -1; // fd of the registered worker, -1 if none
  // Set from JobAssign until JobFinish. A Busy reply also sets it, since the
  // worker sends JobFinish for the job it is running.
  bool worker_busy = false;
  std::optional<Assignment> assignment = std::nullopt;
  std::uint32_t next_request_id = 1; // for requests to the worker
  // Short jobs taken in a row while normal jobs waited.
  int short_streak = 0;
  // Cancelled jobs the worker still runs, sent JobCancel after the current
  // reply so a Register reply comes first.
  std::vector<std::int64_t> cancels_to_send{};
  // JobCancel request IDs awaiting a reply, mapped to their job IDs.
  std::map<std::uint32_t, std::int64_t> cancel_requests{};
  // When the running jobs are lost unless the worker is heard from. Every
  // running job is the worker's once it registers, so one lease covers them.
  std::optional<Clock::time_point> lease_deadline = std::nullopt;
  // When wake_worker runs again, set while something waits for a worker.
  std::optional<Clock::time_point> next_wake = std::nullopt;
  // When to offer jobs that need the GPU again, set while one waits for it.
  std::optional<Clock::time_point> gpu_retry = std::nullopt;
  // When the worker last became idle, unset while it is not.
  std::optional<Clock::time_point> idle_since = std::nullopt;
  // Set from Suspend until the worker refuses or disconnects.
  std::optional<std::uint32_t> suspend_request = std::nullopt;
  // Unix time thump wake --hold set the hold. A held worker is never idle.
  // Kept in memory only, so a Hutch restart drops the hold.
  std::optional<std::uint64_t> held_since = std::nullopt;
  std::optional<SleepRequest> sleep_request = std::nullopt;
  Clock::time_point next_log_cleanup = Clock::now();
  UsagePeriod awake{"awake"};
  UsagePeriod busy{"busy"};
};

int watch(int epoll, int fd) {
  epoll_event event{};
  event.events = EPOLLIN;
  event.data.fd = fd;
  if (epoll_ctl(epoll, EPOLL_CTL_ADD, fd, &event) < 0) {
    std::perror("epoll_ctl(EPOLL_CTL_ADD)");
    return -1;
  }
  return 0;
}

Writer respond(ReplyCode code, std::string message = {}) {
  Writer reply;
  write_reply(reply, {code, std::move(message)});
  return reply;
}

// Sends what the socket takes now and watches EPOLLOUT for the rest.
// Returns false on a send error. The caller closes the client.
bool flush(Server &server, int fd, Client &client) {
  while (!client.outbox.empty()) {
    ssize_t sent =
        send(fd, client.outbox.data(), client.outbox.size(), MSG_NOSIGNAL);
    if (sent < 0 && errno == EINTR) {
      continue;
    }
    if (sent < 0 && errno == EAGAIN) {
      break;
    }
    if (sent < 0) {
      std::perror("send");
      return false;
    }
    client.outbox.erase(0, sent);
    // A client still taking a long reply has not timed out.
    client.deadline = std::max(client.deadline,
                               Clock::now() + client.timeout(server.settings));
  }
  bool want_out = !client.outbox.empty();
  if (want_out == client.watching_out) {
    return true;
  }
  epoll_event event{};
  event.events = want_out ? EPOLLIN | EPOLLOUT : EPOLLIN;
  event.data.fd = fd;
  if (epoll_ctl(server.epoll, EPOLL_CTL_MOD, fd, &event) < 0) {
    std::perror("epoll_ctl(EPOLL_CTL_MOD)");
    return false;
  }
  client.watching_out = want_out;
  return true;
}

// Returns false on a send error or when the client stopped reading. The
// caller closes the client.
bool send_frame(Server &server, int fd, MessageType type,
                std::uint32_t request_id, const Writer &body) {
  Client &client = server.clients.at(fd);
  client.outbox += encode_frame(type, request_id, body.bytes);
  if (client.outbox.size() > max_outbox) {
    std::cerr << "Client stopped reading its replies\n";
    return false;
  }
  return flush(server, fd, client);
}

// While both queues have jobs, takes short_weight short jobs for each normal
// one. A pick counts even if the worker answers Busy or GpuBusy.
std::optional<QueuedJob> pick_next_job(Server &server) {
  bool skip_gpu = server.gpu_retry.has_value();
  std::optional<QueuedJob> short_job =
      next_queued_job(server.db, "short", skip_gpu);
  std::optional<QueuedJob> normal_job =
      next_queued_job(server.db, "normal", skip_gpu);
  if (short_job && (!normal_job || server.short_streak < short_weight)) {
    if (normal_job) {
      ++server.short_streak;
    }
    return short_job;
  }
  server.short_streak = 0;
  return normal_job;
}

// Sends the next queued job to the worker if it is registered and idle.
void dispatch(Server &server) {
  if (server.worker < 0 || server.worker_busy || server.assignment ||
      server.suspend_request) {
    return;
  }
  // The worker's heartbeats call this often enough to need no timer.
  if (server.gpu_retry && *server.gpu_retry <= Clock::now()) {
    server.gpu_retry.reset();
  }
  if (std::optional<QueuedJob> job = pick_next_job(server)) {
    if (clear_log(server.logs_dir, job->id) < 0 ||
        set_job_state(server.db, job->id, "running") < 0) {
      return;
    }
    Writer request;
    request.put_u64(job->id);
    write_job(request, {JobKind::Command, job->cwd, job->args});
    // An older worker refuses these fields, so send them only when needed.
    if (job->timeout != 0 || job->gpu) {
      request.put_u32(job->timeout);
    }
    if (job->gpu) {
      request.put_u8(1);
    }
    std::uint32_t request_id = server.next_request_id++;
    if (!send_frame(server, server.worker, MessageType::JobAssign, request_id,
                    request)) {
      // The worker's connection is broken and closes on its next event.
      set_job_state(server.db, job->id, "queued");
      return;
    }
    std::cout << "Assigned job " << job->id << "\n";
    server.worker_busy = true;
    server.assignment = Assignment{request_id, job->id};
  }
}

// Wakes the workstation if no worker is registered and a job or a thump wake
// waits for one.
void wake_worker(Server &server) {
  if (server.worker >= 0) {
    return;
  }
  bool wanted = std::any_of(server.clients.begin(), server.clients.end(),
                            [](const auto &client) {
                              return client.second.wake_request.has_value();
                            });
  if (!wanted && !next_queued_job(server.db, "short") &&
      !next_queued_job(server.db, "normal")) {
    return;
  }
  if (send_wol(server.wol_addr) < 0) {
    std::cerr << "Could not wake the worker\n";
  }
  server.next_wake = Clock::now() + server.settings.wake_retry;
}

// Returns nullopt if there is no such job, or after printing a database error.
std::optional<std::string> job_state(sqlite3 *db, std::int64_t id) {
  std::optional<std::vector<JobStatus>> jobs = read_jobs(db, id);
  if (!jobs || jobs->empty()) {
    return std::nullopt;
  }
  return jobs->front().state;
}

// Returns -1 after printing a database error.
int reconcile(Server &server, const std::vector<std::uint64_t> &held) {
  std::optional<std::vector<std::int64_t>> failed =
      reconcile_jobs(server.db, held, server.settings.max_retries);
  if (!failed) {
    return -1;
  }
  for (std::int64_t id : *failed) {
    notify(server.db, server.settings.notify, id);
  }
  return 0;
}

// The worker's reply to JobAssign.
void assignment_replied(const Frame &frame, Server &server) {
  if (!server.assignment || frame.request_id != server.assignment->request_id) {
    std::cerr << "Worker replied to unknown request " << frame.request_id
              << "\n";
    return;
  }
  std::int64_t job_id = server.assignment->job_id;
  server.assignment.reset();
  // A job cancelled while this reply was in flight stays cancelled.
  bool cancelled = job_state(server.db, job_id) == "cancelled";
  Reader reader(frame.payload);
  Reply reply = read_reply(reader);
  if (reader.ok() &&
      (reply.code == ReplyCode::Ok || reply.code == ReplyCode::Busy)) {
    // A JobFinish for an older job may have cleared it in the meantime.
    server.worker_busy = true;
    if (reply.code == ReplyCode::Busy && !cancelled) {
      std::cout << "Worker is busy, requeued job " << job_id << "\n";
      set_job_state(server.db, job_id, "queued");
    }
    return;
  }
  if (reader.ok() && reply.code == ReplyCode::GpuBusy) {
    server.worker_busy = false;
    if (!cancelled) {
      std::cout << "The GPU is in use, requeued job " << job_id << "\n";
      set_job_state(server.db, job_id, "queued", std::nullopt,
                    "waiting for the GPU");
      server.gpu_retry = Clock::now() + gpu_retry_interval;
    }
    return;
  }
  std::cerr << "Worker could not start job " << job_id << ": " << reply.message
            << "\n";
  if (!cancelled) {
    set_job_state(server.db, job_id, "failed", std::nullopt,
                  reply.message.substr(0, max_reason));
    notify(server.db, server.settings.notify, job_id);
  }
  server.worker_busy = false;
}

// The worker's reply to JobCancel. NotFound means the job had already exited,
// and its JobFinish follows or came first.
void cancel_replied(const Frame &frame, std::int64_t job_id) {
  Reader reader(frame.payload);
  Reply reply = read_reply(reader);
  if (!reader.ok() ||
      (reply.code != ReplyCode::Ok && reply.code != ReplyCode::NotFound)) {
    std::cerr << "Worker could not stop job " << job_id << ": " << reply.message
              << "\n";
  }
}

Writer finish_job(const std::string &payload, Server &server, int fd) {
  if (fd != server.worker) {
    return respond(ReplyCode::BadRequest, "only the worker finishes jobs");
  }
  Reader request(payload);
  std::uint64_t job_id = request.get_u64();
  std::uint8_t exit_code = request.get_u8();
  if (!request.done()) {
    return respond(ReplyCode::BadRequest, "malformed JobFinish");
  }
  std::cout << "Job " << job_id << " exited with code "
            << static_cast<int>(exit_code) << "\n";
  // A cancelled job stays cancelled and only gains its exit code.
  const char *state = exit_code == 0 ? "done" : "failed";
  std::optional<std::string> old_state = job_state(server.db, job_id);
  if (old_state == "cancelled") {
    state = "cancelled";
  }
  if (set_job_state(server.db, job_id, state, exit_code) < 0) {
    return respond(ReplyCode::Failed, "could not record the job's state");
  }
  // The worker sends JobFinish again if it missed the reply.
  if (old_state == "running") {
    notify(server.db, server.settings.notify, job_id);
  }
  server.worker_busy = false;
  return respond(ReplyCode::Ok);
}

Writer handle_output(const std::string &payload, Server &server, int fd) {
  if (fd != server.worker) {
    return respond(ReplyCode::BadRequest, "only the worker sends job output");
  }
  Reader request(payload);
  std::uint64_t job_id = request.get_u64();
  std::uint64_t offset = request.get_u64();
  std::string bytes = request.get_string();
  if (!request.done()) {
    return respond(ReplyCode::BadRequest, "malformed JobOutput");
  }
  if (store_output(server.logs_dir, job_id, offset, bytes) < 0) {
    return respond(ReplyCode::Failed,
                   "could not store output of job " + std::to_string(job_id));
  }
  return respond(ReplyCode::Ok);
}

// Looks at every byte so the reply time doesn't reveal how much matched.
bool same_token(std::string_view given, std::string_view token) {
  if (given.size() != token.size()) {
    return false;
  }
  unsigned char diff = 0;
  for (std::size_t i = 0; i < token.size(); ++i) {
    diff |= given[i] ^ token[i];
  }
  return diff == 0;
}

bool valid_hello(const Frame &frame, std::string_view token) {
  if (frame.type != MessageType::Hello) {
    return false;
  }
  Reader request(frame.payload);
  std::string given = request.get_string();
  return request.done() && same_token(given, token);
}

Writer handle_submit(const std::string &payload, Server &server) {
  Reader request(payload);
  JobSpec job = read_job(request);
  auto queue = static_cast<Queue>(request.get_u8());
  std::uint32_t timeout = request.more() ? request.get_u32() : 0;
  bool gpu = request.more() && request.get_u8() != 0;
  bool no_retry = request.more() && request.get_u8() != 0;
  if (!request.done() || (queue != Queue::Normal && queue != Queue::Short)) {
    return respond(ReplyCode::BadRequest, "malformed job");
  }
  if (job.kind == JobKind::Script) {
    if (job.args.size() != 1) {
      return respond(ReplyCode::BadRequest, "script takes one name");
    }
    auto script = server.scripts.find(job.args[0]);
    if (script == server.scripts.end()) {
      return respond(ReplyCode::NotFound,
                     unknown_script(server.scripts, job.args[0]));
    }
    job.args = script->second;
  } else if (job.args.empty() || job.args[0].empty()) {
    return respond(ReplyCode::BadRequest, "no command to run");
  }
  Writer resolved;
  write_job(resolved, job);
  if (resolved.bytes.size() > max_job_size) {
    return respond(ReplyCode::BadRequest, "job is larger than " +
                                              std::to_string(max_job_size) +
                                              " bytes");
  }
  std::optional<std::int64_t> id =
      queue_job(server.db, queue == Queue::Short ? "short" : "normal", job.cwd,
                job.args, timeout, gpu, no_retry);
  if (!id) {
    return respond(ReplyCode::Failed, "could not queue job");
  }
  wake_worker(server);
  Writer reply = respond(ReplyCode::Ok);
  reply.put_u64(*id);
  return reply;
}

// A failed send needs no handling: the worker's connection closes, and its
// next Register lists the job again.
void send_cancel(Server &server, std::int64_t job_id) {
  Writer request;
  request.put_u64(job_id);
  std::uint32_t request_id = server.next_request_id++;
  if (send_frame(server, server.worker, MessageType::JobCancel, request_id,
                 request)) {
    std::cout << "Asked the worker to stop job " << job_id << "\n";
    server.cancel_requests[request_id] = job_id;
  }
}

// After dispatch, an idle worker means both queues are empty, or hold only jobs
// waiting for the GPU. Those keep it awake, since Hutch would wake it again.
void track_idle(Server &server) {
  if (server.worker < 0 || server.worker_busy || server.assignment ||
      server.suspend_request || server.held_since || server.gpu_retry) {
    server.idle_since.reset();
  } else if (!server.idle_since) {
    server.idle_since = Clock::now();
  }
}

// The worker's heartbeats call this often enough to need no timer.
void track_usage(Server &server) {
  track_period(server.db, server.awake, server.worker >= 0);
  // An assignment has not started its job yet, and may find the GPU in use.
  track_period(server.db, server.busy,
               server.worker_busy && !server.assignment);
}

// Returns false if the send failed. The worker's connection then closes.
bool send_suspend(Server &server, bool skip_desk_check) {
  Writer request;
  request.put_u8(skip_desk_check ? 1 : 0);
  std::uint32_t request_id = server.next_request_id++;
  if (!send_frame(server, server.worker, MessageType::Suspend, request_id,
                  request)) {
    return false;
  }
  std::cout << "Asked the worker to suspend\n";
  server.suspend_request = request_id;
  return true;
}

// Answers a waiting Sleep, if there is one.
void answer_sleep(Server &server, ReplyCode code, const std::string &message) {
  if (!server.sleep_request) {
    return;
  }
  SleepRequest sleep = *server.sleep_request;
  server.sleep_request.reset();
  Writer reply = respond(
      code, message + (code != ReplyCode::Ok && sleep.released_hold
                           ? ", hold released"
                           : ""));
  if (code == ReplyCode::Ok) {
    reply.put_u8(0);
  }
  // A failed send needs no handling: thump's connection closes.
  send_frame(server, sleep.fd, MessageType::Reply, sleep.request_id, reply);
}

// Always releases the hold. Returns nullopt while the worker decides.
std::optional<Writer> handle_sleep(const Frame &frame, Server &server, int fd) {
  if (!frame.payload.empty()) {
    return respond(ReplyCode::BadRequest, "malformed Sleep");
  }
  bool released_hold = server.held_since.has_value();
  server.held_since.reset();
  std::string released = released_hold ? ", hold released" : "";
  if (server.worker < 0) {
    Writer reply = respond(ReplyCode::Ok);
    reply.put_u8(1);
    return reply;
  }
  // After dispatch, jobs are queued only while one runs or the GPU is in use.
  if (server.worker_busy || server.assignment) {
    return respond(ReplyCode::Busy, "a job is running" + released);
  }
  if (server.gpu_retry) {
    return respond(ReplyCode::Busy, "a job is waiting for the GPU" + released);
  }
  if (server.suspend_request) {
    return respond(ReplyCode::Busy, "a suspend is already in progress");
  }
  if (!send_suspend(server, true)) {
    return respond(ReplyCode::Failed, "could not reach the worker");
  }
  server.sleep_request = SleepRequest{fd, frame.request_id, released_hold};
  return std::nullopt;
}

// Answers every waiting Wake. The waiters keep their wake deadline. Thump
// closes the connection after this reply, and a waiter whose send failed is
// closed at the deadline.
void answer_wakes(Server &server, bool already_awake) {
  Writer reply = respond(ReplyCode::Ok);
  reply.put_u8(already_awake ? 1 : 0);
  for (auto &[fd, client] : server.clients) {
    if (client.wake_request) {
      send_frame(server, fd, MessageType::Reply, *client.wake_request, reply);
      client.wake_request.reset();
    }
  }
}

// Follows the error of a failed Wake, since the hold outlives it.
std::string hold_note(const Server &server) {
  return server.held_since ? ", still held until thump sleep" : "";
}

// The worker's reply to Suspend. After Ok the worker disconnects, and
// close_client clears suspend_request.
void suspend_replied(const Frame &frame, Server &server) {
  Reader reader(frame.payload);
  Reply reply = read_reply(reader);
  if (reader.ok() && reply.code == ReplyCode::Ok) {
    std::cout << "Worker is suspending\n";
    answer_sleep(server, ReplyCode::Ok, {});
    return;
  }
  std::cout << "Worker refused to suspend: " << reply.message << "\n";
  server.suspend_request.reset();
  answer_sleep(server, ReplyCode::Busy, reply.message);
  answer_wakes(server, true);
}

void send_cancels(Server &server) {
  for (std::int64_t job_id : server.cancels_to_send) {
    send_cancel(server, job_id);
  }
  server.cancels_to_send.clear();
}

Writer handle_cancel(const std::string &payload, Server &server) {
  Reader request(payload);
  std::uint64_t id = request.get_u64();
  if (!request.done() || id == 0) {
    return respond(ReplyCode::BadRequest, "malformed Cancel");
  }
  std::optional<std::vector<JobStatus>> jobs = read_jobs(server.db, id);
  if (!jobs) {
    return respond(ReplyCode::Failed, "could not read the job");
  }
  if (jobs->empty()) {
    return respond(ReplyCode::NotFound, "no job " + std::to_string(id));
  }
  const std::string &state = jobs->front().state;
  if (state != "queued" && state != "running") {
    return respond(ReplyCode::BadRequest,
                   "job " + std::to_string(id) + " already " + state);
  }
  if (set_job_state(server.db, id, "cancelled") < 0) {
    return respond(ReplyCode::Failed, "could not cancel the job");
  }
  std::cout << "Cancelled job " << id << "\n";
  // It may have been the only job waiting. The next dispatch finds any others.
  server.gpu_retry.reset();
  // Without a worker, its next Register lists the job if it still runs it.
  if (state == "running" && server.worker >= 0) {
    server.cancels_to_send.push_back(id);
  }
  return respond(ReplyCode::Ok);
}

Writer handle_status(const std::string &payload, Server &server) {
  Reader request(payload);
  std::uint64_t id = request.get_u64();
  if (!request.done()) {
    return respond(ReplyCode::BadRequest, "malformed Status");
  }
  std::optional<std::vector<JobStatus>> jobs = read_jobs(server.db, id);
  if (!jobs) {
    return respond(ReplyCode::Failed, "could not read jobs");
  }
  if (id != 0 && jobs->empty()) {
    return respond(ReplyCode::NotFound, "no job " + std::to_string(id));
  }
  Writer reply = respond(ReplyCode::Ok);
  reply.put_u8(server.worker >= 0 ? 1 : 0);
  reply.put_u64(server.held_since.value_or(0));
  reply.put_u32(jobs->size());
  std::vector<std::string> reasons;
  for (const JobStatus &job : *jobs) {
    write_job_status(reply, job);
    if (job.state == "queued" && server.worker < 0) {
      reasons.push_back("waiting for the workstation to wake");
    } else if (job.state == "queued" && job.reason.empty()) {
      reasons.push_back("waiting for another job");
    } else {
      reasons.push_back(job.reason);
    }
  }
  reply.put_strings(reasons);
  return reply;
}

Writer handle_history(const std::string &payload, Server &server) {
  Reader request(payload);
  std::uint32_t count = request.get_u32();
  std::vector<std::uint64_t> times;
  for (std::uint32_t i = 0; i < count && i <= max_history_days; ++i) {
    times.push_back(request.get_u64());
  }
  if (!request.done() || !std::is_sorted(times.begin(), times.end())) {
    return respond(ReplyCode::BadRequest, "malformed History");
  }
  Writer reply = respond(ReplyCode::Ok);
  for (std::size_t i = 1; i < times.size(); ++i) {
    std::optional<Usage> usage = read_usage(server.db, times[i - 1], times[i]);
    if (!usage) {
      return respond(ReplyCode::Failed, "could not read the history");
    }
    reply.put_u64(usage->awake);
    reply.put_u64(usage->busy);
  }
  return reply;
}

Writer handle_logs(const std::string &payload, Server &server) {
  Reader request(payload);
  std::uint64_t id = request.get_u64();
  std::uint64_t offset = request.get_u64();
  if (!request.done() || id == 0) {
    return respond(ReplyCode::BadRequest, "malformed Logs");
  }
  std::optional<std::vector<JobStatus>> jobs = read_jobs(server.db, id);
  if (!jobs) {
    return respond(ReplyCode::Failed, "could not read the job");
  }
  if (jobs->empty()) {
    return respond(ReplyCode::NotFound, "no job " + std::to_string(id));
  }
  std::string bytes;
  if (read_log(server.logs_dir, id, offset, bytes) < 0) {
    return respond(ReplyCode::Failed, "could not read the job's log");
  }
  const std::string &state = jobs->front().state;
  Writer reply = respond(ReplyCode::Ok);
  reply.put_u64(offset);
  reply.put_u8(state == "queued" || state == "running" ? 0 : 1);
  reply.put_string(bytes);
  return reply;
}

// Hutch drives one workstation, so a second Register is refused. The worker
// retries, and gets in once Hutch notices the old connection is gone.
Writer register_worker(const std::string &payload, Server &server, int fd,
                       Client &client) {
  if (server.worker >= 0) {
    return respond(ReplyCode::BadRequest, "a worker is already registered");
  }
  Reader request(payload);
  std::uint32_t count = request.get_u32();
  std::vector<std::uint64_t> held;
  // The payload limit bounds a real count, so a bad one can't allocate much.
  for (std::uint32_t i = 0; i < count && i <= max_payload / 8; ++i) {
    held.push_back(request.get_u64());
  }
  if (!request.done()) {
    return respond(ReplyCode::BadRequest, "malformed Register");
  }
  // Any other running job was lost when Hutch or the worker restarted.
  if (reconcile(server, held) < 0) {
    return respond(ReplyCode::Failed, "could not reconcile jobs");
  }
  // Jobs cancelled while the worker was away.
  for (std::uint64_t id : held) {
    if (job_state(server.db, id) == "cancelled") {
      server.cancels_to_send.push_back(id);
    }
  }
  std::cout << "Worker registered\n";
  server.worker = fd;
  client.worker = true;
  answer_wakes(server, false);
  return respond(ReplyCode::Ok);
}

// Returns nullopt when there is no reply to send yet: a Wake held until a
// worker registers or refuses to suspend, or a Reply from the worker.
std::optional<Writer> handle_request(const Frame &frame, Server &server, int fd,
                                     Client &client) {
  switch (frame.type) {
  case MessageType::Ping:
  case MessageType::Heartbeat:
    return respond(ReplyCode::Ok);
  case MessageType::Wake: {
    Reader request(frame.payload);
    bool hold = request.get_u8() != 0;
    std::chrono::seconds timeout = server.settings.wake_timeout;
    if (request.more()) {
      timeout = std::chrono::seconds(request.get_u32());
    }
    if (!request.done()) {
      return respond(ReplyCode::BadRequest, "malformed Wake");
    }
    std::cout << "Wake requested\n";
    if (hold && !server.held_since) {
      std::cout << "Holding the worker awake\n";
      server.held_since = std::time(nullptr);
    }
    // track_idle starts the idle time again after this frame.
    server.idle_since.reset();
    // A worker asked to suspend may be about to go, so wait for its answer.
    if (server.worker >= 0 && !server.suspend_request) {
      Writer reply = respond(ReplyCode::Ok);
      reply.put_u8(1);
      return reply;
    }
    if (send_wol(server.wol_addr) < 0) {
      return respond(ReplyCode::Failed,
                     "could not send wake packet" + hold_note(server));
    }
    if (timeout.count() == 0) {
      Writer reply = respond(ReplyCode::Ok);
      reply.put_u8(0);
      return reply;
    }
    server.next_wake = Clock::now() + server.settings.wake_retry;
    client.wake_request = frame.request_id;
    client.wake_timeout = timeout;
    client.deadline = Clock::now() + timeout;
    return std::nullopt;
  }
  case MessageType::Submit:
    std::cout << "Job submitted\n";
    return handle_submit(frame.payload, server);
  case MessageType::ListScripts: {
    std::vector<std::string> names;
    for (const auto &script : server.scripts) {
      names.push_back(script.first);
    }
    Writer reply = respond(ReplyCode::Ok);
    reply.put_strings(names);
    return reply;
  }
  case MessageType::Hello:
    return respond(ReplyCode::BadRequest, "already authenticated");
  case MessageType::Register:
    return register_worker(frame.payload, server, fd, client);
  case MessageType::JobFinish:
    return finish_job(frame.payload, server, fd);
  case MessageType::JobOutput:
    return handle_output(frame.payload, server, fd);
  case MessageType::Status:
    return handle_status(frame.payload, server);
  case MessageType::History:
    return handle_history(frame.payload, server);
  case MessageType::Logs:
    return handle_logs(frame.payload, server);
  case MessageType::Reply:
    if (fd == server.worker) {
      auto cancel = server.cancel_requests.find(frame.request_id);
      if (cancel != server.cancel_requests.end()) {
        cancel_replied(frame, cancel->second);
        server.cancel_requests.erase(cancel);
      } else if (frame.request_id == server.suspend_request) {
        suspend_replied(frame, server);
      } else {
        assignment_replied(frame, server);
      }
      return std::nullopt;
    }
    break;
  case MessageType::Cancel:
    std::cout << "Cancel requested\n";
    return handle_cancel(frame.payload, server);
  case MessageType::Sleep:
    std::cout << "Sleep requested\n";
    return handle_sleep(frame, server, fd);
  case MessageType::JobAssign:
  case MessageType::JobCancel:
  case MessageType::Suspend:
    break;
  }
  // Also reached by types from a newer release, which have no case above.
  std::string type = std::to_string(static_cast<int>(frame.type));
  std::cerr << "Unexpected message type " << type << "\n";
  return respond(ReplyCode::BadRequest,
                 "this Hutch does not support message type " + type);
}

int accept_client(Server &server) {
  int fd =
      accept4(server.listener, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
  if (fd < 0) {
    if (errno == EAGAIN || errno == EINTR || errno == ECONNABORTED) {
      return 0;
    }
    std::perror("accept4");
    return -1;
  }
  if (watch(server.epoll, fd) < 0) {
    close(fd);
    return -1;
  }
  server.clients[fd] =
      Client{{}, Clock::now() + server.settings.client_timeout, false};
  if (server.clients.size() == max_clients) {
    if (epoll_ctl(server.epoll, EPOLL_CTL_DEL, server.listener, nullptr) < 0) {
      std::perror("epoll_ctl(EPOLL_CTL_DEL)");
      return -1;
    }
  }
  return 0;
}

int close_client(Server &server, int fd) {
  bool was_full = server.clients.size() == max_clients;
  if (fd == server.worker) {
    std::cout << "Worker disconnected\n";
    server.worker = -1;
    // Running jobs stay running until the worker registers again and says
    // which it still has, or its lease expires.
    server.worker_busy = false;
    server.assignment.reset();
    server.cancels_to_send.clear();
    server.cancel_requests.clear();
    server.idle_since.reset();
    server.suspend_request.reset();
    answer_sleep(server, ReplyCode::Failed,
                 "the worker disconnected before answering");
    track_usage(server);
    wake_worker(server);
  } else if (server.sleep_request && server.sleep_request->fd == fd) {
    server.sleep_request.reset();
  }
  close(fd);
  server.clients.erase(fd);
  return was_full ? watch(server.epoll, server.listener) : 0;
}

int read_client(Server &server, int fd, Client &client) {
  char buffer[4096];
  ssize_t n = recv(fd, buffer, sizeof(buffer), 0);
  if (n < 0) {
    if (errno == EAGAIN || errno == EINTR) {
      return 0;
    }
    std::perror("recv");
    return close_client(server, fd);
  }
  if (n == 0) {
    return close_client(server, fd);
  }
  client.buffer.append(buffer, n);
  Frame frame;
  while (true) {
    Decoded decoded = decode_frame(client.buffer, frame);
    if (decoded == Decoded::NeedMore) {
      return 0;
    }
    if (decoded == Decoded::Invalid) {
      std::cerr << "Invalid frame from client\n";
      return close_client(server, fd);
    }
    std::optional<Writer> body;
    if (client.authenticated) {
      body = handle_request(frame, server, fd, client);
    } else if (valid_hello(frame, server.token)) {
      client.authenticated = true;
      body = respond(ReplyCode::Ok);
    } else {
      std::cerr << "Rejected client without a valid Hello\n";
      body = respond(ReplyCode::Unauthorized, "missing or wrong token");
    }
    if ((body && !send_frame(server, fd, MessageType::Reply, frame.request_id,
                             *body)) ||
        !client.authenticated) {
      return close_client(server, fd);
    }
    // A held Wake keeps the wake deadline handle_request set.
    if (!client.wake_request) {
      client.deadline = Clock::now() + client.timeout(server.settings);
    }
    // Heartbeats keep this going while the worker has nothing else to send.
    if (client.worker) {
      server.lease_deadline = Clock::now() + server.settings.lease_duration;
    }
    // After the reply, so the worker reads its Register reply before any
    // JobCancel or JobAssign. Trying on every frame also covers Submit and
    // JobFinish.
    send_cancels(server);
    dispatch(server);
    track_idle(server);
    track_usage(server);
  }
}

// Recompute the earliest deadline after each batch. A new request may be
// due before any of the clients already waiting.
int next_timeout(const Server &server) {
  auto next = server.next_log_cleanup;
  for (const auto &[fd, client] : server.clients) {
    next = std::min(next, client.deadline);
  }
  if (server.lease_deadline) {
    next = std::min(next, *server.lease_deadline);
  }
  if (server.next_wake) {
    next = std::min(next, *server.next_wake);
  }
  if (server.idle_since) {
    next = std::min(next, *server.idle_since + server.settings.idle_timeout);
  }
  auto delay = std::max(next - Clock::now(), Clock::duration::zero());
  return std::chrono::ceil<std::chrono::milliseconds>(delay).count();
}

int on_timer(Server &server) {
  Clock::time_point now = Clock::now();
  std::vector<int> expired;
  for (const auto &[fd, client] : server.clients) {
    if (client.deadline <= now) {
      expired.push_back(fd);
    }
  }
  for (int fd : expired) {
    const Client &client = server.clients.at(fd);
    if (client.wake_request) {
      std::cerr << "Wake timed out\n";
      // The client is closed next, so a failed send needs no handling.
      send_frame(server, fd, MessageType::Reply, *client.wake_request,
                 respond(ReplyCode::Failed,
                         "worker did not register within " +
                             std::to_string(client.wake_timeout.count()) +
                             " s" + hold_note(server)));
    } else {
      std::cerr << "Client timed out\n";
    }
    if (close_client(server, fd) < 0) {
      return -1;
    }
  }
  if (server.lease_deadline && *server.lease_deadline <= now) {
    server.lease_deadline.reset();
    // Any database error is printed, and the jobs wait for the next Register.
    reconcile(server, {});
    wake_worker(server);
  }
  if (server.next_wake && *server.next_wake <= now) {
    server.next_wake.reset();
    wake_worker(server);
  }
  if (server.idle_since &&
      *server.idle_since + server.settings.idle_timeout <= now) {
    server.idle_since.reset();
    send_suspend(server, false);
  }
  if (server.next_log_cleanup <= now) {
    delete_old_logs(server.db, server.logs_dir);
    server.next_log_cleanup = now + log_cleanup_interval;
  }
  return 0;
}

// The listener must be nonblocking.
int run_server(int listener, const char *token, const char *wol_addr,
               sqlite3 *db, const Scripts &scripts, const std::string &logs_dir,
               const Settings &settings) {
  sigset_t handled_signals;
  sigemptyset(&handled_signals);
  sigaddset(&handled_signals, SIGTERM);
  sigaddset(&handled_signals, SIGINT);
  sigaddset(&handled_signals, SIGCHLD); // from programs notify starts
  if (sigprocmask(SIG_BLOCK, &handled_signals, nullptr) < 0) {
    std::perror("sigprocmask");
    return -1;
  }
  int signals = signalfd(-1, &handled_signals, SFD_NONBLOCK | SFD_CLOEXEC);
  if (signals < 0) {
    std::perror("signalfd");
    return -1;
  }
  int epoll = epoll_create1(EPOLL_CLOEXEC);
  if (epoll < 0) {
    std::perror("epoll_create1");
    return -1;
  }
  if (watch(epoll, listener) < 0 || watch(epoll, signals) < 0) {
    return -1;
  }
  Server server{epoll,   listener, token,    wol_addr, db,
                scripts, logs_dir, settings, {}};
  // Jobs left running by the previous Hutch get a full lease, so the worker
  // can register and report them first.
  server.lease_deadline = Clock::now() + server.settings.lease_duration;
  epoll_event events[16];
  while (true) {
    int timeout = next_timeout(server);
    if (timeout == 0) {
      if (on_timer(server) < 0) {
        return -1;
      }
      continue;
    }
    int count = epoll_wait(epoll, events, std::size(events), timeout);
    if (count < 0) {
      if (errno == EINTR) {
        continue;
      }
      std::perror("epoll_wait");
      return -1;
    }
    for (int i = 0; i < count; ++i) {
      int fd = events[i].data.fd;
      int result = 0;
      if (fd == signals) {
        signalfd_siginfo signal;
        if (read(signals, &signal, sizeof(signal)) < 0) {
          std::perror("read(signalfd)");
          return -1;
        }
        if (signal.ssi_signo != SIGCHLD) {
          return 0;
        }
        while (waitpid(-1, nullptr, WNOHANG) > 0) {
        }
      } else if (fd == listener) {
        result = accept_client(server);
      } else if (auto client = server.clients.find(fd);
                 client != server.clients.end()) {
        std::uint32_t ready = events[i].events;
        if ((ready & EPOLLOUT) && !flush(server, fd, client->second)) {
          result = close_client(server, fd);
        } else if (ready & ~EPOLLOUT) {
          result = read_client(server, fd, client->second);
        }
      }
      if (result < 0) {
        return -1;
      }
    }
  }
}
