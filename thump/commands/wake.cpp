#include "../client.hpp"
#include "commands.hpp"
#include "common/settings.hpp"

#include <iostream>
#include <optional>
#include <string>

int run_wake(const Context &context, const Args &args) {
  bool hold = false;
  bool no_wait = false;
  int timeout = 0; // 0 leaves it to Hutch
  bool valid = true;
  for (size_t i = 0; i < args.size() && valid; ++i) {
    if (args[i] == "--hold") {
      hold = true;
    } else if (args[i] == "--no-wait") {
      no_wait = true;
    } else {
      valid = args[i] == "--timeout" && ++i < args.size() &&
              parse_int(args[i], timeout);
    }
  }
  if (!valid || (no_wait && timeout != 0)) {
    std::cerr << "Usage: thump wake [--hold] [--no-wait | --timeout <s>]\n";
    return 2;
  }
  auto wake_timeout = default_wake_timeout;
  if (!read_setting("HUTCH_WAKE_TIMEOUT", wake_timeout)) {
    return 2;
  }
  Writer request;
  request.put_u8(hold ? 1 : 0);
  // An older Hutch refuses this field, so send it only when it's needed.
  if (no_wait || timeout != 0) {
    request.put_u32(timeout);
    wake_timeout = std::chrono::seconds(timeout);
  }
  // Leave Hutch time to send its own timeout reply first.
  std::optional<std::string> body =
      send_command(context.hutch_addr, context.token, MessageType::Wake,
                   request.bytes, wake_timeout + default_reply_timeout);
  if (!body) {
    return 1;
  }
  Reader reply(*body);
  bool already_awake = reply.get_u8() != 0;
  if (!reply.ok()) {
    std::cerr << "Hutch sent an invalid reply\n";
    return 1;
  }
  std::cout << (already_awake ? "Worker was already awake\n"
                : no_wait     ? "Wake packet sent\n"
                              : "Worker is awake\n");
  if (hold) {
    std::cout << "Held awake until thump sleep\n";
  }
  return 0;
}
