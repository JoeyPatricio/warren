#include "../client.hpp"
#include "commands.hpp"

#include <iostream>
#include <optional>
#include <string>

int run_wake(const Context &context, const Args &args) {
  if (!args.empty()) {
    std::cerr << "Usage: thump wake\n";
    return 2;
  }
  // Leave Hutch time to send its own timeout reply first.
  std::optional<std::string> body =
      send_command(context.hutch_addr, context.token, MessageType::Wake, {},
                   wake_timeout + default_reply_timeout);
  if (!body) {
    return 1;
  }
  Reader reply(*body);
  bool already_awake = reply.get_u8() != 0;
  if (!reply.done()) {
    std::cerr << "Hutch sent an invalid reply\n";
    return 1;
  }
  std::cout << (already_awake ? "Worker was already awake\n"
                              : "Worker is awake\n");
  return 0;
}
