#include "client.hpp"

#include <cstdio>
#include <iostream>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

// Thump sends one request per connection, so any fixed ID will do.
constexpr std::uint32_t request_id = 1;

std::optional<std::string> send_command(const char *hutch_addr,
                                        MessageType type,
                                        std::string_view payload) {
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
  // Allow time in the backlog for Hutch to expire a client.
  timeval timeout{10, 0};
  if (setsockopt(clientSocket, SOL_SOCKET, SO_RCVTIMEO, &timeout,
                 sizeof(timeout)) < 0) {
    std::perror("setsockopt(SO_RCVTIMEO)");
    close(clientSocket);
    return std::nullopt;
  }
  std::string request = encode_frame(type, request_id, payload);
  if (send(clientSocket, request.data(), request.size(), MSG_NOSIGNAL) < 0) {
    std::perror("send");
    close(clientSocket);
    return std::nullopt;
  }
  std::string buffer;
  Frame frame;
  Decoded decoded;
  while ((decoded = decode_frame(buffer, frame)) == Decoded::NeedMore) {
    char chunk[1024];
    ssize_t n = recv(clientSocket, chunk, sizeof(chunk), 0);
    if (n < 0) {
      std::perror("recv");
      close(clientSocket);
      return std::nullopt;
    }
    if (n == 0) {
      std::cerr << "Hutch closed the connection without replying\n";
      close(clientSocket);
      return std::nullopt;
    }
    buffer.append(chunk, n);
  }
  close(clientSocket);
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
