#pragma once

#include "common/protocol.hpp"

#include <cstdint>
#include <optional>

// A started job. Its pidfd becomes readable when the job exits.
struct RunningJob {
  std::uint64_t id;
  int pidfd;
};

// Runs job.args in job.cwd, or in the worker's own directory if cwd is empty.
// Returns nullopt after printing why if the child could not be created.
std::optional<RunningJob> start_job(std::uint64_t id, const JobSpec &job);

// Reaps an exited job and closes its pidfd. Returns the exit code, or 128 plus
// the signal number if a signal killed it.
std::uint8_t reap_job(const RunningJob &job);
