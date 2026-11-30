#include "../client.hpp"
#include "commands.hpp"

#include <iostream>
#include <optional>
#include <string>

int run_submit(const Context &context, const Args &args) {
  if (args.size() == 1 && args[0] == "--list") {
    std::optional<std::string> names =
        send_command(context.hutch_addr, "scripts");
    if (!names) {
      return 1;
    }
    if (!names->empty()) {
      std::cout << *names << "\n";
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
  std::string request;
  if (fields >= 2 && args[form] == "--") {
    request = "submit";
    ++form;
  } else if (fields == 2 && args[form] == "--ask") {
    request = "ask";
    ++form;
  } else if (fields == 1 && !args[form].empty() && args[form][0] != '-') {
    request = "script";
  } else {
    std::cerr << "Usage: thump submit [--cwd <dir>] <script>\n"
                 "       thump submit [--cwd <dir>] -- <cmd> [args]\n"
                 "       thump submit [--cwd <dir>] --ask <prompt>\n"
                 "       thump submit --list\n";
    return 2;
  }
  // An empty cwd selects the worker's default directory.
  request += '\0';
  request += cwd;
  request += '\0';
  for (size_t i = form; i < args.size(); ++i) {
    request += args[i];
    request += '\0';
  }
  std::optional<std::string> id = send_command(context.hutch_addr, request);
  if (!id) {
    return 1;
  }
  std::cout << *id << "\n";
  return 0;
}
