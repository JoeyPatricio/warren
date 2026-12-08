#include "client.hpp"

#include <cerrno>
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

namespace {

// The handshake sends one frame at a time, so a fixed ID will do.
constexpr std::uint32_t handshake_id = 1;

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
  int fd = socket(addr->ai_family, addr->ai_socktype, 0);
  if (fd < 0) {
    std::perror("socket");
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
  // Keeps exchange from waiting forever if Hutch never answers the handshake.
  // run() only calls recv once poll says the socket is readable.
  timeval timeout{10, 0};
  if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0) {
    std::perror("setsockopt(SO_RCVTIMEO)");
    close(fd);
    return -1;
  }
  return fd;
}

// Sends one handshake frame and waits for its reply. Returns the Ok body, or
// nullopt after printing why.
std::optional<std::string> exchange(int socket, MessageType type,
                                    std::string_view payload) {
  std::string request = encode_frame(type, handshake_id, payload);
  if (send(socket, request.data(), request.size(), MSG_NOSIGNAL) < 0) {
    std::perror("send");
    return std::nullopt;
  }
  std::string buffer;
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
      pending_heartbeat(other.pending_heartbeat) {
  // other's destructor still runs, and must not close the socket.
  other.fd = -1;
}

Connection::~Connection() {
  if (fd >= 0) {
    close(fd);
  }
}

void Connection::run() {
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

  /* Event loop */
  pollfd fds[] = {{fd, POLLIN, 0}, {timer, POLLIN, 0}};
  while (true) {
    if (poll(fds, std::size(fds), -1) < 0) {
      if (errno == EINTR) {
        continue;
      }
      std::perror("poll");
      break;
    }
    // Socket first, so a heartbeat reply that arrived alongside the next tick
    // is counted before that tick checks for it. POLLHUP and POLLERR go to
    // read_frames too, and its recv reports them.
    if (fds[0].revents != 0 && read_frames() < 0) {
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
  }
  close(timer);
}

std::optional<std::uint32_t> Connection::send_frame(MessageType type,
                                                    std::string_view payload) {
  // 1. Take next_id and increment it.
  // 2. encode_frame with that ID, then send with MSG_NOSIGNAL.
  // 3. If send fails, print why and return nullopt. Otherwise return the ID.
  return std::nullopt;
}

int Connection::on_heartbeat_timer() {
  // 1. If pending_heartbeat is set, the last one got no reply. Print that
  //    Hutch stopped answering and return -1.
  // 2. send_frame a Heartbeat (add it to MessageType first).
  // 3. Store the returned ID in pending_heartbeat, or return -1 if it failed.
  return -1;
}

int Connection::read_frames() {
  // 1. recv into a chunk. Error: print and return -1. Zero: Hutch closed the
  //    connection, print that and return -1.
  // 2. Append the chunk to buffer.
  // 3. Loop decode_frame on buffer: Frame goes to handle_frame (return -1 if
  //    it does), NeedMore returns 0, Invalid prints and returns -1.
  return -1;
}

int Connection::handle_frame(const Frame &frame) {
  // 1. Not a Reply: unexpected for now, print and return -1. JobAssign goes
  //    here later.
  // 2. Request ID isn't pending_heartbeat: print and return -1.
  // 3. read_reply. Malformed or not Ok: print and return -1.
  // 4. Clear pending_heartbeat and return 0.
  return -1;
}

std::optional<Connection> connect_to_hutch(const char *hutch_addr,
                                           const char *token) {
  int fd = connect_socket(hutch_addr);
  if (fd < 0) {
    return std::nullopt;
  }
  // From here on, the destructor closes the socket on every failure.
  Connection connection(fd);
  Writer hello;
  hello.put_string(token);
  if (!exchange(connection.fd, MessageType::Hello, hello.bytes) ||
      !exchange(connection.fd, MessageType::Register, {})) {
    return std::nullopt;
  }
  return connection;
}
