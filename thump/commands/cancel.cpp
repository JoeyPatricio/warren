#include "../client.hpp"
#include "commands.hpp"

#include <charconv>
#include <cstdint>
#include <iostream>

int run_cancel(const Context &context, const Args &args) {
  std::uint64_t id = 0;
  bool valid = args.size() == 1;
  if (valid) {
    const char *end = args[0].data() + args[0].size();
    valid = std::from_chars(args[0].data(), end, id).ptr == end && id != 0;
  }
  if (!valid) {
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
