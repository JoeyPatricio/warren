#pragma once

#include "common/protocol.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

// One authenticated, registered connection to Hutch. The destructor closes
// the socket, so each reconnect starts from a fresh object.
class Connection {
public:
  Connection(Connection &&other) noexcept;
  Connection(const Connection &) = delete;
  Connection &operator=(const Connection &) = delete;
  ~Connection();

  // Sends heartbeats and handles frames from Hutch. Returns after printing
  // why once the connection fails.
  void run();

private:
  explicit Connection(int fd) : fd(fd) {}
  friend std::optional<Connection> connect_to_hutch(const char *hutch_addr,
                                                    const char *token);

  // Returns the request ID, or nullopt if send failed.
  std::optional<std::uint32_t> send_frame(MessageType type,
                                          std::string_view payload = {});
  // The handlers return -1 when the connection is dead.
  int on_heartbeat_timer();
  int read_frames();
  int handle_frame(const Frame &frame);

  int fd;
  std::string buffer; // unparsed bytes, kept across recv calls
  std::uint32_t next_id = 1;
  std::optional<std::uint32_t> pending_heartbeat;
};

// Connects, sends Hello with the token, then Register. Returns nullopt after
// printing why if any step fails.
std::optional<Connection> connect_to_hutch(const char *hutch_addr,
                                           const char *token);
