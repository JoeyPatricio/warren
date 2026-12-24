#include "client.hpp"

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string_view>
#include <thread>

// Long enough not to spin while Hutch is down, short enough that the worker
// re-registers soon after the Pi or the network comes back.
constexpr std::chrono::seconds retry_delay{ 2 };

int main(int argc, char **argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--version") {
    std::cout << "warren-worker " WARREN_VERSION "\n";
    return 0;
  }
  if (argc > 1) {
    std::cerr << "Usage: warren-worker [--version]\n";
    return 2;
  }
  std::cout << std::unitbuf;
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
  WorkerState state;
  for (;;) {
    // run() does this while connected.
    if (state.job) {
      enforce_deadline(*state.job);
    }
    // Scoped to one pass, so the socket closes before the retry.
    if (std::optional<Connection> connection =
            connect_to_hutch(hutch_addr, token, state)) {
      connection->run(state);
    }
    std::this_thread::sleep_for(retry_delay);
  }
}
