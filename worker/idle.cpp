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
// Leaves room for a desktop and a browser, which always hold some.
constexpr double min_gpu_free = 0.8;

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

// Runs command in a shell and returns what it printed, or nullopt after
// printing why it failed. The event loop waits meanwhile, so the 9 seconds this
// can take plus a heartbeat interval must stay under Hutch's worker timeout.
std::optional<std::string> read_command(const char *command) {
  FILE *out = popen((std::string("timeout -k 1 8 ") + command).c_str(), "r");
  if (out == nullptr) {
    std::perror("popen");
    return std::nullopt;
  }
  std::string output;
  char chunk[4096];
  size_t n;
  while ((n = std::fread(chunk, 1, sizeof(chunk), out)) > 0) {
    output.append(chunk, n);
  }
  if (pclose(out) != 0) {
    std::cerr << command << " failed\n";
    return std::nullopt;
  }
  return output;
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
  std::optional<std::string> json =
      read_command("loginctl list-sessions --json=short");
  if (!json) {
    return "could not list login sessions";
  }
  // Each session is a flat object whose fields hold no braces. Only user
  // sessions count: the manager session is never idle.
  const std::string id_field = "\"session\":\"";
  size_t start = 0;
  size_t end;
  while ((end = json->find('}', start)) != std::string::npos) {
    std::string session = json->substr(start, end - start);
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

// Returns whether the first GPU has enough free memory to count as unused, or
// nullopt after printing why it could not tell.
std::optional<bool> gpu_is_free() {
  std::optional<std::string> output =
      read_command("nvidia-smi --id=0 --query-gpu=memory.free,memory.total "
                   "--format=csv,noheader,nounits");
  if (!output) {
    return std::nullopt;
  }
  int free = 0;
  int total = 0;
  if (std::sscanf(output->c_str(), "%d, %d", &free, &total) != 2) {
    std::cerr << "nvidia-smi reported unexpected memory: " << *output << "\n";
    return std::nullopt;
  }
  return free >= total * min_gpu_free;
}
