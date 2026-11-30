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
  // A directory starting with '-' is almost always a forgotten value, as in
  // "--cwd -- ./bench".
  if (args.size() >= 2 && args[0] == "--cwd" && !args[1].empty() &&
      args[1][0] != '-') {
    cwd = args[1];
    form = 2;
  }
  size_t fields = args.size() - form;
  // "submit" runs an executable, "ask" starts the worker's coding agent, and
  // "script" runs a saved script that Hutch looks up by name.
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
  // Arguments may contain spaces or newlines but never NUL, so ending each
  // field with NUL keeps them intact. An empty cwd means the worker's default.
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
