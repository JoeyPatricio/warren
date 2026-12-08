#include "../client.hpp"
#include "commands.hpp"

#include <iostream>

int run_ping(const Context &context, const Args &args) {
  if (!args.empty()) {
    std::cerr << "Usage: thump ping\n";
    return 2;
  }
  return send_command(context.hutch_addr, context.token, MessageType::Ping) ? 0
                                                                            : 1;
}
