#include "client.hpp"

#include <cstdio>
#include <iostream>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

// Thump waits for each reply before sending again, so any fixed ID will do.
constexpr std::uint32_t request_id = 1;

// Sends one request and returns the body of an Ok reply.
std::optional<std::string> exchange(int socket, MessageType type,
                                    std::string_view payload) {
  std::string request = encode_frame(type, request_id, payload);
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
      frame.request_id != request_id) {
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

std::optional<std::string> send_command(const char *hutch_addr,
                                        const char *token, MessageType type,
                                        std::string_view payload,
                                        std::chrono::seconds reply_timeout) {
  if (payload.size() > max_payload) {
    std::cerr << "Request is larger than " << max_payload << " bytes\n";
    return std::nullopt;
  }
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo *addr;
  int err = getaddrinfo(hutch_addr, std::to_string(default_port).c_str(),
                        &hints, &addr);
  if (err != 0) {
    std::cerr << "Could not resolve " << hutch_addr << ": " << gai_strerror(err)
              << "\n";
    return std::nullopt;
  }
  int clientSocket = socket(addr->ai_family, addr->ai_socktype, 0);
  if (clientSocket < 0) {
    std::perror("socket");
    freeaddrinfo(addr);
    return std::nullopt;
  }
  int connected = connect(clientSocket, addr->ai_addr, addr->ai_addrlen);
  freeaddrinfo(addr);
  if (connected < 0) {
    std::perror("connect");
    close(clientSocket);
    return std::nullopt;
  }
  timeval timeout{static_cast<time_t>(reply_timeout.count()), 0};
  if (setsockopt(clientSocket, SOL_SOCKET, SO_RCVTIMEO, &timeout,
                 sizeof(timeout)) < 0) {
    std::perror("setsockopt(SO_RCVTIMEO)");
    close(clientSocket);
    return std::nullopt;
  }
  Writer hello;
  hello.put_string(token);
  std::optional<std::string> body =
      exchange(clientSocket, MessageType::Hello, hello.bytes);
  if (body) {
    body = exchange(clientSocket, type, payload);
  }
  close(clientSocket);
  return body;
}
