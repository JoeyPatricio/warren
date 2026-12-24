#include "client.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <iterator>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <utility>

void suspend_and_wait();
std::optional<std::string> workstation_in_use();
std::optional<bool> gpu_is_free();

namespace {

// The handshake sends one frame at a time, so a fixed ID will do.
constexpr std::uint32_t handshake_id = 1;
// The worker stops reading a job's output at this many unacknowledged chunks,
// so a chatty job can't delay heartbeat replies on a slow link.
constexpr std::size_t max_unacked_chunks = 16;
// How often to check on what a stopped job left running. No event reports it.
constexpr std::int64_t group_poll_ms = 100;

// Returns -1 after printing why unless the whole frame was sent.
int send_all(int fd, const std::string &frame) {
  ssize_t sent = send(fd, frame.data(), frame.size(), MSG_NOSIGNAL);
  if (sent < 0) {
    std::perror("send");
    return -1;
  }
  // SO_SNDTIMEO can cut a send short.
  if (static_cast<std::size_t>(sent) < frame.size()) {
    std::cerr << "Hutch stopped reading\n";
    return -1;
  }
  return 0;
}

// getaddrinfo, socket and connect. Returns the fd, or -1 after printing why.
int connect_socket(const char *hutch_addr) {
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo *addr;
  int err = getaddrinfo(hutch_addr, std::to_string(default_port).c_str(),
                        &hints, &addr);
  if (err != 0) {
    std::cerr << "Could not resolve " << hutch_addr << ": " << gai_strerror(err)
              << "\n";
    return -1;
  }
  // CLOEXEC, or a job would keep the connection open after the worker exits.
  int fd = socket(addr->ai_family, addr->ai_socktype | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    std::perror("socket");
    freeaddrinfo(addr);
    return -1;
  }
  // Keeps exchange from waiting forever if Hutch never answers the handshake.
  // run() only calls recv once poll says the socket is readable. The send
  // limit also covers connect, and keeps job output from blocking run() after
  // the network drops. Job deadlines wait while any of these block.
  timeval timeout{10, 0};
  if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0) {
    std::perror("setsockopt(SO_RCVTIMEO)");
    close(fd);
    freeaddrinfo(addr);
    return -1;
  }
  if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) < 0) {
    std::perror("setsockopt(SO_SNDTIMEO)");
    close(fd);
    freeaddrinfo(addr);
    return -1;
  }
  int connected = connect(fd, addr->ai_addr, addr->ai_addrlen);
  freeaddrinfo(addr);
  if (connected < 0) {
    std::perror("connect");
    close(fd);
    return -1;
  }
  return fd;
}

// Sends one handshake frame and waits for its reply. Returns the Ok body, or
// nullopt after printing why. Bytes after the reply stay in buffer, since
// Hutch can send JobAssign right after the Register reply.
std::optional<std::string> exchange(int socket, std::string &buffer,
                                    MessageType type,
                                    std::string_view payload) {
  std::string request = encode_frame(type, handshake_id, payload);
  if (send_all(socket, request) < 0) {
    return std::nullopt;
  }
  Frame frame;
  Decoded decoded;
  while ((decoded = decode_frame(buffer, frame)) == Decoded::NeedMore) {
    char chunk[1024];
    ssize_t n = recv(socket, chunk, sizeof(chunk), 0);
    if (n < 0) {
      std::perror("recv");
      return std::nullopt;
    }
    if (n == 0) {
      std::cerr << "Hutch closed the connection without replying\n";
      return std::nullopt;
    }
    buffer.append(chunk, n);
  }
  if (decoded == Decoded::Invalid || frame.type != MessageType::Reply ||
      frame.request_id != handshake_id) {
    std::cerr << "Hutch sent an invalid reply\n";
    return std::nullopt;
  }
  Reader reader(frame.payload);
  Reply reply = read_reply(reader);
  std::string body = reader.get_rest();
  if (!reader.done()) {
    std::cerr << "Hutch sent an invalid reply\n";
    return std::nullopt;
  }
  if (reply.code != ReplyCode::Ok) {
    std::cerr << "Hutch: " << reply.message << "\n";
    return std::nullopt;
  }
  return body;
}

} // namespace

Connection::Connection(Connection &&other) noexcept
    : fd(other.fd), buffer(std::move(other.buffer)), next_id(other.next_id),
      pending_heartbeat(other.pending_heartbeat),
      pending_finishes(std::move(other.pending_finishes)),
      pending_outputs(std::move(other.pending_outputs)) {
  // other's destructor still runs, and must not close the socket.
  other.fd = -1;
}

Connection::~Connection() {
  if (fd >= 0) {
    close(fd);
  }
}

void Connection::run(WorkerState &state) {
  /* Heartbeat timer */
  int timer = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC);
  if (timer < 0) {
    std::perror("timerfd_create");
    return;
  }
  // First tick one interval from now, then every interval after that.
  itimerspec spec{};
  spec.it_value.tv_sec = heartbeat_interval.count();
  spec.it_interval = spec.it_value;
  if (timerfd_settime(timer, 0, &spec, nullptr) < 0) {
    std::perror("timerfd_settime");
    close(timer);
    return;
  }

  // Output and results from before a reconnect, and frames that came with the
  // handshake. Output goes first, so a finished job's log is complete.
  for (const OutputChunk &chunk : state.unacked_output) {
    if (send_output(chunk) < 0) {
      close(timer);
      return;
    }
  }
  for (const auto &[job_id, exit_code] : state.unreported) {
    if (report_finish(job_id, exit_code) < 0) {
      close(timer);
      return;
    }
  }
  if (handle_buffered(state) < 0) {
    close(timer);
    return;
  }

  /* Event loop */
  // poll skips the job entries while their fd is -1.
  pollfd fds[] = {
      {fd, POLLIN, 0}, {timer, POLLIN, 0}, {-1, POLLIN, 0}, {-1, POLLIN, 0}};
  while (true) {
    int timeout = -1;
    if (state.job) {
      enforce_deadline(*state.job);
      if (state.job->deadline) {
        auto left = std::chrono::ceil<std::chrono::milliseconds>(
            *state.job->deadline - std::chrono::steady_clock::now());
        // The heartbeat timer wakes poll sooner than any longer wait.
        timeout = std::clamp<std::int64_t>(
            left.count(), 0, state.job->exit_code ? group_poll_ms : 60'000);
      }
    }
    fds[2].fd = state.job ? state.job->pidfd : -1;
    fds[3].fd = state.job && state.unacked_output.size() < max_unacked_chunks
                    ? state.job->output
                    : -1;
    if (poll(fds, std::size(fds), timeout) < 0) {
      if (errno == EINTR) {
        continue;
      }
      std::perror("poll");
      break;
    }
    // Socket first, so a heartbeat reply that arrived alongside the next tick
    // is counted before that tick checks for it. POLLHUP and POLLERR go to
    // read_frames too, and its recv reports them.
    if (fds[0].revents != 0 && read_frames(state) < 0) {
      break;
    }
    if (fds[1].revents & POLLIN) {
      // Until the expiration count is read, the timer stays readable and
      // poll returns at once.
      std::uint64_t expirations;
      if (read(timer, &expirations, sizeof(expirations)) < 0) {
        std::perror("read(timerfd)");
        break;
      }
      if (on_heartbeat_timer() < 0) {
        break;
      }
    }
    // Before the exit, which closes the output. POLLHUP alone is end of file.
    if (fds[3].revents != 0 && on_job_output(state) < 0) {
      break;
    }
    if (state.job && job_ended(*state.job) && on_job_exit(state) < 0) {
      break;
    }
  }
  close(timer);
}

std::optional<std::uint32_t> Connection::send_frame(MessageType type,
                                                    std::string_view payload) {
  std::uint32_t id = next_id++;
  std::string request = encode_frame(type, id, payload);
  if (send_all(fd, request) < 0) {
    return std::nullopt;
  }
  return id;
}

int Connection::send_reply(std::uint32_t request_id, const Reply &reply) {
  Writer body;
  write_reply(body, reply);
  return send_all(fd, encode_frame(MessageType::Reply, request_id, body.bytes));
}

int Connection::report_finish(std::uint64_t job_id, std::uint8_t exit_code) {
  Writer request;
  request.put_u64(job_id);
  request.put_u8(exit_code);
  std::optional<std::uint32_t> id =
      send_frame(MessageType::JobFinish, request.bytes);
  if (!id) {
    return -1;
  }
  pending_finishes[*id] = job_id;
  return 0;
}

int Connection::send_output(const OutputChunk &chunk) {
  Writer request;
  request.put_u64(chunk.job_id);
  request.put_u64(chunk.offset);
  request.put_string(chunk.bytes);
  std::optional<std::uint32_t> id =
      send_frame(MessageType::JobOutput, request.bytes);
  if (!id) {
    return -1;
  }
  pending_outputs.insert(*id);
  return 0;
}

int Connection::on_job_output(WorkerState &state) {
  std::uint64_t offset = state.job->output_size;
  std::string bytes = read_output(*state.job);
  if (bytes.empty()) {
    return 0;
  }
  // Kept until Hutch acknowledges it, so a reconnect sends it again.
  state.unacked_output.push_back({state.job->id, offset, std::move(bytes)});
  return send_output(state.unacked_output.back());
}

int Connection::on_heartbeat_timer() {
  if (pending_heartbeat) {
    std::cerr << "Hutch stopped answering heartbeats\n";
    return -1;
  }
  pending_heartbeat = send_frame(MessageType::Heartbeat);
  return pending_heartbeat ? 0 : -1;
}

int Connection::on_job_exit(WorkerState &state) {
  std::uint64_t job_id = state.job->id;
  // Only what is there now: a background process the job left behind can hold
  // the pipe open. Once the connection fails, the rest is only queued.
  int sent = 0;
  for (int left = output_waiting(*state.job); left > 0;) {
    std::uint64_t offset = state.job->output_size;
    std::string bytes = read_output(*state.job);
    if (bytes.empty()) {
      break;
    }
    left -= bytes.size();
    state.unacked_output.push_back({job_id, offset, std::move(bytes)});
    if (sent == 0) {
      sent = send_output(state.unacked_output.back());
    }
  }
  if (state.job->output >= 0) {
    close(state.job->output);
  }
  std::uint8_t exit_code = *state.job->exit_code;
  state.job.reset();
  std::cout << "Job " << job_id << " exited with code "
            << static_cast<int>(exit_code) << "\n";
  // Kept until Hutch acknowledges it, so a reconnect sends it again.
  state.unreported[job_id] = exit_code;
  return sent < 0 ? -1 : report_finish(job_id, exit_code);
}

int Connection::read_frames(WorkerState &state) {
  char chunk[1024];
  ssize_t n = recv(fd, chunk, sizeof(chunk), 0);
  if (n < 0) {
    std::perror("recv");
    return -1;
  }
  if (n == 0) {
    std::cerr << "Hutch closed the connection\n";
    return -1;
  }
  buffer.append(chunk, n);
  return handle_buffered(state);
}

int Connection::handle_buffered(WorkerState &state) {
  // One recv can hold several frames, or the tail of one and the start of
  // the next.
  Frame frame;
  while (true) {
    switch (decode_frame(buffer, frame)) {
    case Decoded::Frame:
      if (handle_frame(frame, state) < 0) {
        return -1;
      }
      break;
    case Decoded::NeedMore:
      return 0;
    case Decoded::Invalid:
      std::cerr << "Hutch sent an invalid frame\n";
      return -1;
    }
  }
}

int Connection::handle_frame(const Frame &frame, WorkerState &state) {
  if (frame.type == MessageType::JobAssign) {
    return on_job_assign(frame, state);
  }
  if (frame.type == MessageType::JobCancel) {
    return on_job_cancel(frame, state);
  }
  if (frame.type == MessageType::Suspend) {
    return on_suspend(frame, state);
  }
  if (frame.type != MessageType::Reply) {
    std::string type = std::to_string(static_cast<int>(frame.type));
    std::cerr << "Unexpected message type " << type << " from Hutch\n";
    return send_reply(frame.request_id,
                      {ReplyCode::BadRequest,
                       "this worker does not support message type " + type});
  }
  auto finish = pending_finishes.find(frame.request_id);
  bool output = pending_outputs.erase(frame.request_id) != 0;
  if (frame.request_id != pending_heartbeat &&
      finish == pending_finishes.end() && !output) {
    std::cerr << "Hutch replied to unknown request " << frame.request_id
              << "\n";
    return -1;
  }
  Reader reader(frame.payload);
  Reply reply = read_reply(reader);
  if (!reader.ok()) {
    std::cerr << "Hutch sent an invalid reply\n";
    return -1;
  }
  if (reply.code != ReplyCode::Ok) {
    std::cerr << "Hutch: " << reply.message << "\n";
    // Output Hutch can't store is dropped, or a full disk would stop the job.
    if (!output) {
      return -1;
    }
  }
  if (output) {
    state.unacked_output.pop_front();
  } else if (finish != pending_finishes.end()) {
    state.unreported.erase(finish->second);
    pending_finishes.erase(finish);
  } else {
    pending_heartbeat.reset();
  }
  return 0;
}

int Connection::on_job_assign(const Frame &frame, WorkerState &state) {
  Reader request(frame.payload);
  std::uint64_t job_id = request.get_u64();
  JobSpec job = read_job(request);
  std::chrono::seconds timeout(request.more() ? request.get_u32() : 0);
  bool gpu = request.more() && request.get_u8() != 0;
  if (!request.done() || job.kind != JobKind::Command || job.args.empty()) {
    return send_reply(frame.request_id,
                      {ReplyCode::BadRequest, "malformed job"});
  }
  if (state.job) {
    return send_reply(
        frame.request_id,
        {ReplyCode::Busy, "running job " + std::to_string(state.job->id)});
  }
  if (gpu) {
    std::optional<bool> gpu_free = gpu_is_free();
    if (!gpu_free) {
      return send_reply(frame.request_id,
                        {ReplyCode::Failed, "could not check the GPU"});
    }
    if (!*gpu_free) {
      return send_reply(frame.request_id,
                        {ReplyCode::GpuBusy, "the GPU is in use"});
    }
  }
  state.job = start_job(job_id, job, timeout);
  if (!state.job) {
    return send_reply(frame.request_id,
                      {ReplyCode::Failed, "could not start job"});
  }
  std::cout << "Started job " << job_id << "\n";
  return send_reply(frame.request_id, {ReplyCode::Ok, {}});
}

int Connection::on_job_cancel(const Frame &frame, WorkerState &state) {
  Reader request(frame.payload);
  std::uint64_t job_id = request.get_u64();
  if (!request.done()) {
    return send_reply(frame.request_id,
                      {ReplyCode::BadRequest, "malformed JobCancel"});
  }
  if (!state.job || state.job->id != job_id) {
    return send_reply(frame.request_id,
                      {ReplyCode::NotFound,
                       "not running job " + std::to_string(job_id)});
  }
  // The job's exit is reported by JobFinish like any other.
  stop_job(*state.job);
  std::cout << "Stopping job " << job_id << "\n";
  return send_reply(frame.request_id, {ReplyCode::Ok, {}});
}

int Connection::on_suspend(const Frame &frame, const WorkerState &state) {
  Reader request(frame.payload);
  bool skip_desk_check = request.get_u8() != 0;
  if (!request.done()) {
    return send_reply(frame.request_id,
                      {ReplyCode::BadRequest, "malformed Suspend"});
  }
  if (state.job) {
    return send_reply(frame.request_id,
                      {ReplyCode::Busy,
                       "running job " + std::to_string(state.job->id)});
  }
  if (!state.unreported.empty()) {
    return send_reply(frame.request_id,
                      {ReplyCode::Busy, "job results not acknowledged"});
  }
  if (std::optional<std::string> in_use =
          skip_desk_check ? std::nullopt : workstation_in_use()) {
    return send_reply(frame.request_id, {ReplyCode::Busy, *in_use});
  }
  if (send_reply(frame.request_id, {ReplyCode::Ok, {}}) < 0) {
    return -1;
  }
  // Hutch sees the close now instead of 15 s after the workstation sleeps.
  shutdown(fd, SHUT_RDWR);
  suspend_and_wait();
  return -1;
}

std::optional<Connection> connect_to_hutch(const char *hutch_addr,
                                           const char *token,
                                           const WorkerState &state) {
  int fd = connect_socket(hutch_addr);
  if (fd < 0) {
    return std::nullopt;
  }
  // From here on, the destructor closes the socket on every failure.
  Connection connection(fd);
  Writer hello;
  hello.put_string(token);
  // Hutch requeues any running job not listed here.
  Writer jobs;
  jobs.put_u32(state.unreported.size() + (state.job ? 1 : 0));
  if (state.job) {
    jobs.put_u64(state.job->id);
  }
  for (const auto &[job_id, exit_code] : state.unreported) {
    jobs.put_u64(job_id);
  }
  if (!exchange(connection.fd, connection.buffer, MessageType::Hello,
                hello.bytes) ||
      !exchange(connection.fd, connection.buffer, MessageType::Register,
                jobs.bytes)) {
    return std::nullopt;
  }
  return connection;
}
