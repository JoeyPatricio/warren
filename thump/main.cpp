#include "commands/commands.hpp"

#include <cstdlib>
#include <iostream>
#include <string_view>

struct Command {
  std::string_view name;
  std::string_view description;
  int (*run)(const Context &context, const Args &args);
};

const Command commands[] = {
    {"wake", "Wake the workstation", run_wake},
    {"sleep", "Release any hold and suspend the workstation", run_sleep},
    {"submit", "Submit a job to be run", run_submit},
    {"ping", "Check that Hutch is reachable", run_ping},
    {"status", "Show recent jobs, or one job", run_status},
    {"logs", "Show a job's output, -f to follow it", run_logs},
    {"wait", "Wait for a job and exit with its exit code", run_wait},
    {"history", "Show awake and busy time per day", run_history},
    {"cancel", "Cancel a queued or running job", run_cancel},
};

void print_usage(std::ostream &out) {
  out << "Usage: thump <command> [args]\n"
         "       thump --help | --version\n\n"
         "Commands:\n";
  for (const Command &command : commands) {
    out << "  " << command.name << "\t" << command.description << "\n";
  }
}

int main(int argc, char **argv) {
  if (argc < 2) {
    print_usage(std::cerr);
    return 2;
  }
  std::string_view name = argv[1];
  if (name == "--help") {
    print_usage(std::cout);
    return 0;
  }
  if (name == "--version") {
    std::cout << "thump " WARREN_VERSION "\n";
    return 0;
  }
  for (const Command &command : commands) {
    if (command.name != name) {
      continue;
    }
    const char *hutch_addr = std::getenv("HUTCH_ADDR");
    if (hutch_addr == nullptr) {
      std::cerr << "HUTCH_ADDR is not set\n";
      return 1;
    }
    const char *token = std::getenv("HUTCH_TOKEN");
    if (token == nullptr) {
      std::cerr << "HUTCH_TOKEN is not set\n";
      return 1;
    }
    return command.run(Context{hutch_addr, token}, Args(argv + 2, argv + argc));
  }
  std::cerr << "Unknown command: " << name << "\n";
  print_usage(std::cerr);
  return 2;
}
