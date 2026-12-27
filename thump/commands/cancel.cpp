#include "../client.hpp"
#include "commands.hpp"

#include <cstdint>
#include <iostream>

int run_cancel(const Context &context, const Args &args) {
  std::uint64_t id = 0;
  if (args.size() != 1 || !parse_id(args[0], id)) {
    std::cerr << "Usage: thump cancel <id>\n";
    return 2;
  }
  Writer request;
  request.put_u64(id);
  return send_command(context.hutch_addr, context.token, MessageType::Cancel,
                      request.bytes)
             ? 0
             : 1;
}
