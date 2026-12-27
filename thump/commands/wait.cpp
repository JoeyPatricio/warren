#include "commands.hpp"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <optional>
#include <thread>

// How often to ask whether the job has finished.
constexpr std::chrono::seconds wait_interval{1};

int run_wait(const Context &context, const Args &args) {
  std::uint64_t id = 0;
  if (args.size() != 1 || !parse_id(args[0], id)) {
    std::cerr << "Usage: thump wait <id>\n";
    return 2;
  }
  while (true) {
    std::optional<Status> status = fetch_status(context, id);
    if (!status) {
      return 1;
    }
    const JobStatus &job = status->jobs[0];
    if (job.state == "queued" || job.state == "running") {
      std::this_thread::sleep_for(wait_interval);
      continue;
    }
    // On stderr, so a script's output holds only what it prints itself.
    std::cerr << "Job " << id << " " << job.state
              << (job.reason.empty() ? "" : ": " + job.reason) << "\n";
    // A cancelled job gets its exit code only once it has shut down.
    return job.state == "cancelled" ? 1 : job.exit_code.value_or(1);
  }
}
