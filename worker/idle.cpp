#include <chrono>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <unistd.h>

namespace {

// How long to wait for the workstation to go down once logind accepted the
// suspend. An inhibitor can still block it after systemctl returns.
constexpr std::chrono::seconds suspend_wait{60};

std::chrono::nanoseconds clock_now(clockid_t clock) {
  timespec now{};
  clock_gettime(clock, &now);
  return std::chrono::seconds(now.tv_sec) +
         std::chrono::nanoseconds(now.tv_nsec);
}

// CLOCK_MONOTONIC stops while the workstation sleeps and CLOCK_BOOTTIME
// doesn't, so their difference grows with each suspend.
std::chrono::nanoseconds time_asleep() {
  return clock_now(CLOCK_BOOTTIME) - clock_now(CLOCK_MONOTONIC);
}

} // namespace

// Returning before the workstation sleeps would let the worker register
// again and take a job just before it goes down.
void suspend_and_wait() {
  std::chrono::nanoseconds asleep = time_asleep();
  std::cout << "Suspending\n";
  if (std::system("systemctl suspend") != 0) {
    std::cerr << "systemctl suspend failed\n";
    return;
  }
  for (int i = 0; i < suspend_wait.count(); ++i) {
    if (time_asleep() - asleep > std::chrono::seconds(1)) {
      std::cout << "Resumed\n";
      return;
    }
    sleep(1);
  }
  std::cerr << "Did not suspend within " << suspend_wait.count() << " s\n";
}
