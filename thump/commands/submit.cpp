#include "../client.hpp"
#include "commands.hpp"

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
    if (!reply.done()) {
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
  if (args.size() >= 2 && args[0] == "--cwd" && !args[1].empty() &&
      args[1][0] != '-') {
    cwd = args[1];
    form = 2;
  }
  size_t fields = args.size() - form;
  JobSpec job{JobKind::Script, std::string(cwd), {}};
  if (fields >= 2 && args[form] == "--") {
    job.kind = JobKind::Command;
    ++form;
  } else if (fields == 2 && args[form] == "--ask") {
    job.kind = JobKind::Agent;
    ++form;
  } else if (fields == 1 && !args[form].empty() && args[form][0] != '-') {
    job.kind = JobKind::Script;
  } else {
    std::cerr << "Usage: thump submit [--cwd <dir>] <script>\n"
                 "       thump submit [--cwd <dir>] -- <cmd> [args]\n"
                 "       thump submit [--cwd <dir>] --ask <prompt>\n"
                 "       thump submit --list\n";
    return 2;
  }
  job.args.assign(args.begin() + form, args.end());
  Writer request;
  write_job(request, job);
  std::optional<std::string> body = send_command(
      context.hutch_addr, context.token, MessageType::Submit, request.bytes);
  if (!body) {
    return 1;
  }
  Reader reply(*body);
  std::uint64_t id = reply.get_u64();
  if (!reply.done()) {
    std::cerr << "Hutch sent an invalid reply\n";
    return 1;
  }
  std::cout << id << "\n";
  return 0;
}
