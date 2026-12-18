#pragma once

#include "common/protocol.hpp"

#include <cstdint>
#include <optional>
#include <string>

// A started job. Its pidfd becomes readable when the job exits.
struct RunningJob {
  std::uint64_t id;
  int pid; // also the ID of the job's process group
  int pidfd;
  int output; // read end of the job's stdout and stderr, -1 once closed
  std::uint64_t output_size = 0; // bytes read so far
};

// Runs job.args in job.cwd, or in the worker's own directory if cwd is empty.
// Returns nullopt after printing why if the child could not be created.
std::optional<RunningJob> start_job(std::uint64_t id, const JobSpec &job);

// Sends SIGTERM to the job and every process in its group.
void stop_job(const RunningJob &job);

// Reads up to 64 KiB of output. Returns an empty string and closes output at
// end of file or after printing an error. Blocks if there is nothing to read.
std::string read_output(RunningJob &job);

// Returns how many bytes of output are waiting to be read.
int output_waiting(const RunningJob &job);

// Reaps an exited job and closes its pidfd and output. Returns the exit code,
// or 128 plus the signal number if a signal killed it.
std::uint8_t reap_job(const RunningJob &job);
