#include "client.hpp"

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <thread>

// Long enough not to spin while Hutch is down, short enough that the worker
// re-registers soon after the Pi or the network comes back.
constexpr std::chrono::seconds retry_delay{ 2 };

int main() {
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
    // Scoped to one pass, so the socket closes before the retry.
    if (std::optional<Connection> connection =
            connect_to_hutch(hutch_addr, token, state)) {
      connection->run(state);
    }
    std::this_thread::sleep_for(retry_delay);
  }
}
