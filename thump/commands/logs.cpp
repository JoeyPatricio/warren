#include "../client.hpp"
#include "commands.hpp"

#include <charconv>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <thread>

// How often -f asks for new output once it has shown everything.
constexpr std::chrono::seconds follow_interval{1};

int run_logs(const Context &context, const Args &args) {
  std::uint64_t id = 0;
  bool follow = false;
  bool valid = true;
  for (std::string_view arg : args) {
    if (arg == "-f" && !follow) {
      follow = true;
    } else if (id == 0) {
      const char *end = arg.data() + arg.size();
      valid = std::from_chars(arg.data(), end, id).ptr == end && id != 0;
    } else {
      valid = false;
    }
    if (!valid) {
      break;
    }
  }
  if (!valid || id == 0) {
    std::cerr << "Usage: thump logs <id> [-f]\n";
    return 2;
  }
  std::uint64_t offset = 0;
  while (true) {
    Writer request;
    request.put_u64(id);
    request.put_u64(offset);
    std::optional<std::string> body = send_command(
        context.hutch_addr, context.token, MessageType::Logs, request.bytes);
    if (!body) {
      return 1;
    }
    Reader reply(*body);
    std::uint64_t start = reply.get_u64();
    bool complete = reply.get_u8() != 0;
    std::string bytes = reply.get_string();
    if (!reply.done()) {
      std::cerr << "Hutch sent an invalid reply\n";
      return 1;
    }
    // On stderr, so a redirected log holds only the job's output.
    if (start < offset) {
      std::cerr << "[job " << id << " started again]\n";
    } else if (start > offset) {
      std::cerr << "[" << start - offset << " bytes not kept]\n";
    }
    if (!(std::cout << bytes << std::flush)) {
      std::cerr << "Could not write the log\n";
      return 1;
    }
    offset = start + bytes.size();
    if (!bytes.empty()) {
      continue;
    }
    if (!follow || complete) {
      return 0;
    }
    std::this_thread::sleep_for(follow_interval);
  }
}
