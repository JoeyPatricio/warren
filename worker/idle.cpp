#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <optional>
#include <string>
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

// Returns why the workstation is in use, or nullopt if every user session is
// idle as logind reports it. A failure counts as in use: staying awake is the
// safer mistake.
std::optional<std::string> workstation_in_use() {
  FILE *out = popen("loginctl list-sessions --json=short", "r");
  if (out == nullptr) {
    std::perror("popen");
    return "could not list login sessions";
  }
  std::string json;
  char chunk[4096];
  size_t n;
  while ((n = std::fread(chunk, 1, sizeof(chunk), out)) > 0) {
    json.append(chunk, n);
  }
  if (pclose(out) != 0) {
    std::cerr << "loginctl list-sessions failed\n";
    return "could not list login sessions";
  }
  // Each session is a flat object whose fields hold no braces. Only user
  // sessions count: the manager session is never idle.
  const std::string id_field = "\"session\":\"";
  size_t start = 0;
  size_t end;
  while ((end = json.find('}', start)) != std::string::npos) {
    std::string session = json.substr(start, end - start);
    start = end + 1;
    if (session.find("\"class\":\"user\"") == std::string::npos ||
        session.find("\"idle\":false") == std::string::npos) {
      continue;
    }
    size_t id = session.find(id_field);
    if (id == std::string::npos) {
      return "a login session is not idle";
    }
    id += id_field.size();
    return "session " + session.substr(id, session.find('"', id) - id) +
           " is not idle";
  }
  return std::nullopt;
}
