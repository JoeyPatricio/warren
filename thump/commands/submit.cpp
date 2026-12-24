#include "../client.hpp"
#include "commands.hpp"
#include "common/settings.hpp"

#include <iostream>
#include <optional>
#include <string>
#include <vector>

int run_submit(const Context &context, const Args &args) {
  if (args.size() == 1 && args[0] == "--list") {
    std::optional<std::string> body = send_command(
        context.hutch_addr, context.token, MessageType::ListScripts);
    if (!body) {
      return 1;
    }
    Reader reply(*body);
    std::vector<std::string> names = reply.get_strings();
    if (!reply.ok()) {
      std::cerr << "Hutch sent an invalid reply\n";
      return 1;
    }
    for (const std::string &name : names) {
      std::cout << name << "\n";
    }
    return 0;
  }
  size_t form = 0;
  std::string_view cwd;
  Queue queue = Queue::Normal;
  int timeout = 0; // 0 for no limit
  while (form < args.size()) {
    if (args[form] == "--short") {
      queue = Queue::Short;
      ++form;
    } else if (args[form] == "--cwd" && form + 1 < args.size() &&
               !args[form + 1].empty() && args[form + 1][0] != '-') {
      cwd = args[form + 1];
      form += 2;
    } else if (args[form] == "--timeout" && form + 1 < args.size() &&
               parse_int(args[form + 1], timeout)) {
      form += 2;
    } else {
      break;
    }
  }
  size_t fields = args.size() - form;
  JobSpec job{JobKind::Script, std::string(cwd), {}};
  if (fields >= 2 && args[form] == "--") {
    job.kind = JobKind::Command;
    ++form;
  } else if (fields == 1 && !args[form].empty() && args[form][0] != '-') {
    job.kind = JobKind::Script;
  } else {
    std::cerr << "Usage: thump submit [options] <script>\n"
                 "       thump submit [options] -- <cmd> [args]\n"
                 "       thump submit --list\n"
                 "Options: --short, --cwd <dir>, --timeout <s>\n";
    return 2;
  }
  job.args.assign(args.begin() + form, args.end());
  Writer request;
  write_job(request, job);
  request.put_u8(static_cast<std::uint8_t>(queue));
  // An older Hutch refuses this field, so send it only when it's needed.
  if (timeout != 0) {
    request.put_u32(timeout);
  }
  std::optional<std::string> body = send_command(
      context.hutch_addr, context.token, MessageType::Submit, request.bytes);
  if (!body) {
    return 1;
  }
  Reader reply(*body);
  std::uint64_t id = reply.get_u64();
  if (!reply.ok()) {
    std::cerr << "Hutch sent an invalid reply\n";
    return 1;
  }
  std::cout << id << "\n";
  return 0;
}
