#include "queue.hpp"

#include <algorithm>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <optional>
#include <spawn.h>
#include <string>
#include <unistd.h>
#include <vector>

// The most of a job's command line a notification carries, in bytes.
constexpr std::size_t max_command = 200;

// Runs program with the job's ID, state, reason or exit code, and command.
// Doesn't wait for it: run_server reaps it on SIGCHLD.
void notify(sqlite3 *db, const char *program, std::int64_t job_id) {
  if (program == nullptr) {
    return;
  }
  std::optional<std::vector<JobStatus>> jobs = read_jobs(db, job_id);
  if (!jobs || jobs->empty()) {
    return;
  }
  JobStatus &job = jobs->front();
  std::string id = std::to_string(job_id);
  std::string detail = job.reason;
  if (detail.empty() && job.exit_code) {
    detail = "exit code " + std::to_string(*job.exit_code);
  }
  std::string command;
  for (const std::string &arg : job.job.args) {
    command += (command.empty() ? "" : " ") + arg;
  }
  command.resize(std::min(command.size(), max_command));
  char *args[] = {const_cast<char *>(program),
                  id.data(),
                  job.state.data(),
                  detail.data(),
                  command.data(),
                  nullptr};

  // run_server blocks signals, and the program would inherit that.
  sigset_t none;
  sigemptyset(&none);
  posix_spawnattr_t attributes;
  posix_spawnattr_init(&attributes);
  posix_spawnattr_setsigmask(&attributes, &none);
  posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGMASK);
  int error =
      posix_spawn(nullptr, program, nullptr, &attributes, args, environ);
  posix_spawnattr_destroy(&attributes);
  if (error != 0) {
    std::cerr << "Could not run " << program << ": " << std::strerror(error)
              << "\n";
  }
}
