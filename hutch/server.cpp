#include "common/protocol.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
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
#include <sys/timerfd.h>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <vector>

using Scripts = std::map<std::string, std::vector<std::string>>;

std::optional<std::int64_t> queue_job(sqlite3 *db, const char *kind,
                                      const std::string &cwd,
                                      const std::vector<std::string> &job);
std::string unknown_script(const Scripts &scripts, const std::string &name);
int send_wol(const char *mac_address);

using Clock = std::chrono::steady_clock;

constexpr size_t max_clients = 64;
// How long a client may go without completing a frame.
constexpr std::chrono::seconds client_timeout{5};
// A worker is idle between heartbeats, so its limit lets two go missing.
constexpr std::chrono::seconds worker_timeout{heartbeat_interval * 3};

struct Client {
  std::string buffer;
  Clock::time_point deadline;
  bool authenticated = false;
  bool worker = false;
  // request_id of a Wake whose reply is held until a worker registers.
  std::optional<std::uint32_t> wake_request = std::nullopt;
};

struct Server {
  int epoll;
  int listener;
  int timer;
  std::string_view token;
  const char *wol_addr;
  sqlite3 *db;
  const Scripts &scripts;
  std::unordered_map<int, Client> clients;
  int worker = -1; // fd of the registered worker, -1 if none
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

int arm_timer(int timer, Clock::duration delay) {
  auto seconds = std::chrono::duration_cast<std::chrono::seconds>(delay);
  itimerspec spec{};
  spec.it_value.tv_sec = seconds.count();
  spec.it_value.tv_nsec = std::chrono::nanoseconds(delay - seconds).count();
  if (timerfd_settime(timer, 0, &spec, nullptr) < 0) {
    std::perror("timerfd_settime");
    return -1;
  }
  return 0;
}

Writer respond(ReplyCode code, std::string message = {}) {
  Writer reply;
  write_reply(reply, {code, std::move(message)});
  return reply;
}

// Returns false if the reply could not be sent. The caller closes the client.
bool send_reply(int fd, std::uint32_t request_id, const Writer &body) {
  std::string reply = encode_frame(MessageType::Reply, request_id, body.bytes);
  // A partial send would leave half a frame on the stream.
  ssize_t sent = send(fd, reply.data(), reply.size(), MSG_NOSIGNAL);
  if (sent == static_cast<ssize_t>(reply.size())) {
    return true;
  }
  if (sent < 0) {
    std::perror("send");
  } else {
    std::cerr << "Reply did not fit in the socket buffer\n";
  }
  return false;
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
  if (!request.done()) {
    return respond(ReplyCode::BadRequest, "malformed job");
  }
  const char *kind = "command";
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
    return respond(ReplyCode::BadRequest, job.kind == JobKind::Agent
                                              ? "no prompt"
                                              : "no command to run");
  } else if (job.kind == JobKind::Agent) {
    if (job.args.size() > 1) {
      return respond(ReplyCode::BadRequest, "ask takes one prompt");
    }
    kind = "agent";
  }
  std::optional<std::int64_t> id =
      queue_job(server.db, kind, job.cwd, job.args);
  if (!id) {
    return respond(ReplyCode::Failed, "could not queue job");
  }
  Writer reply = respond(ReplyCode::Ok);
  reply.put_u64(*id);
  return reply;
}

// Hutch drives one workstation, so a second Register is refused. The worker
// retries, and gets in once Hutch notices the old connection is gone.
Writer register_worker(Server &server, int fd, Client &client) {
  if (server.worker >= 0) {
    return respond(ReplyCode::BadRequest, "a worker is already registered");
  }
  std::cout << "Worker registered\n";
  server.worker = fd;
  client.worker = true;
  // Waiters keep their wake_timeout deadline. Thump closes the connection
  // after this reply, and a waiter whose send failed is closed at the deadline.
  Writer woke = respond(ReplyCode::Ok);
  woke.put_u8(0);
  for (auto &[waiter_fd, waiter] : server.clients) {
    if (waiter.wake_request) {
      send_reply(waiter_fd, *waiter.wake_request, woke);
      waiter.wake_request.reset();
    }
  }
  return respond(ReplyCode::Ok);
}

// Returns nullopt for a Wake whose reply is held until a worker registers.
std::optional<Writer> handle_request(const Frame &frame, Server &server, int fd,
                                     Client &client) {
  switch (frame.type) {
  case MessageType::Ping:
  case MessageType::Heartbeat:
    return respond(ReplyCode::Ok);
  case MessageType::Wake: {
    std::cout << "Wake requested\n";
    if (server.worker >= 0) {
      Writer reply = respond(ReplyCode::Ok);
      reply.put_u8(1);
      return reply;
    }
    if (send_wol(server.wol_addr) < 0) {
      return respond(ReplyCode::Failed, "could not send wake packet");
    }
    client.wake_request = frame.request_id;
    client.deadline = Clock::now() + wake_timeout;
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
    return register_worker(server, fd, client);
  case MessageType::Reply:
    break;
  }
  std::cerr << "Unexpected message type " << static_cast<int>(frame.type)
            << "\n";
  return respond(ReplyCode::BadRequest, "unexpected message");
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
  if (server.clients.empty() && arm_timer(server.timer, client_timeout) < 0) {
    close(fd);
    return -1;
  }
  server.clients[fd] = Client{{}, Clock::now() + client_timeout, false};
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
    if ((body && !send_reply(fd, frame.request_id, *body)) ||
        !client.authenticated) {
      return close_client(server, fd);
    }
    // A held Wake keeps the wake_timeout deadline handle_request set.
    if (!client.wake_request) {
      client.deadline =
          Clock::now() + (client.worker ? worker_timeout : client_timeout);
    }
  }
}

int expire_clients(Server &server) {
  // Accepting a client can rearm the timer between epoll_wait and read.
  std::uint64_t expirations;
  if (read(server.timer, &expirations, sizeof(expirations)) < 0 &&
      errno != EAGAIN) {
    std::perror("read(timerfd)");
    return -1;
  }
  Clock::time_point now = Clock::now();
  Clock::time_point next = Clock::time_point::max();
  std::vector<int> expired;
  for (const auto &[fd, client] : server.clients) {
    if (client.deadline <= now) {
      expired.push_back(fd);
    } else {
      next = std::min(next, client.deadline);
    }
  }
  for (int fd : expired) {
    const Client &client = server.clients.at(fd);
    if (client.wake_request) {
      std::cerr << "Wake timed out\n";
      // The client is closed next, so a failed send needs no handling.
      send_reply(fd, *client.wake_request,
                 respond(ReplyCode::Failed,
                         "worker did not register within " +
                             std::to_string(wake_timeout.count()) + " s"));
    } else {
      std::cerr << "Client timed out\n";
    }
    if (close_client(server, fd) < 0) {
      return -1;
    }
  }
  return server.clients.empty() ? 0 : arm_timer(server.timer, next - now);
}

// The listener must be nonblocking.
int run_server(int listener, const char *token, const char *wol_addr,
               sqlite3 *db, const Scripts &scripts) {
  sigset_t stop_signals;
  sigemptyset(&stop_signals);
  sigaddset(&stop_signals, SIGTERM);
  sigaddset(&stop_signals, SIGINT);
  if (sigprocmask(SIG_BLOCK, &stop_signals, nullptr) < 0) {
    std::perror("sigprocmask");
    return -1;
  }
  int signals = signalfd(-1, &stop_signals, SFD_NONBLOCK | SFD_CLOEXEC);
  if (signals < 0) {
    std::perror("signalfd");
    return -1;
  }
  int timer = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
  if (timer < 0) {
    std::perror("timerfd_create");
    return -1;
  }
  int epoll = epoll_create1(EPOLL_CLOEXEC);
  if (epoll < 0) {
    std::perror("epoll_create1");
    return -1;
  }
  if (watch(epoll, listener) < 0 || watch(epoll, timer) < 0 ||
      watch(epoll, signals) < 0) {
    return -1;
  }
  Server server{epoll, listener, timer, token, wol_addr, db, scripts, {}};
  epoll_event events[16];
  while (true) {
    int count = epoll_wait(epoll, events, std::size(events), -1);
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
        return 0;
      } else if (fd == listener) {
        result = accept_client(server);
      } else if (fd == timer) {
        result = expire_clients(server);
      } else if (auto client = server.clients.find(fd);
                 client != server.clients.end()) {
        // A timer event in this batch may have expired the client.
        result = read_client(server, fd, client->second);
      }
      if (result < 0) {
        return -1;
      }
    }
  }
}
