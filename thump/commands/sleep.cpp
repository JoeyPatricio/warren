#include "../client.hpp"
#include "commands.hpp"

#include <iostream>
#include <optional>
#include <string>

int run_sleep(const Context &context, const Args &args) {
  if (!args.empty()) {
    std::cerr << "Usage: thump sleep\n";
    return 2;
  }
  std::optional<std::string> body =
      send_command(context.hutch_addr, context.token, MessageType::Sleep);
  if (!body) {
    return 1;
  }
  Reader reply(*body);
  bool already_asleep = reply.get_u8() != 0;
  if (!reply.done()) {
    std::cerr << "Hutch sent an invalid reply\n";
    return 1;
  }
  std::cout << (already_asleep ? "Workstation was already asleep\n"
                               : "Workstation is suspending\n");
  return 0;
}
