#pragma once

#include "common/protocol.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

// A started job. Its pidfd becomes readable when its first process exits.
struct RunningJob {
  std::uint64_t id;
  int pid;    // also the ID of the job's process group
  int pidfd;  // -1 once the first process is reaped
  int output; // read end of the job's stdout and stderr, -1 once closed
  std::uint64_t output_size = 0; // bytes read so far
  // When enforce_deadline acts: at the time limit, or once a stopping job has
  // had its grace period.
  std::optional<std::chrono::steady_clock::time_point> deadline = std::nullopt;
  bool stopping = false;
  bool timed_out = false;
  std::optional<std::uint8_t> exit_code = std::nullopt; // set once reaped
};

// Runs job.args in job.cwd, or in the worker's own directory if cwd is empty.
// Stops it after timeout unless that is 0. Returns nullopt after printing why
// if the child could not be created.
std::optional<RunningJob> start_job(std::uint64_t id, const JobSpec &job,
                                    std::chrono::seconds timeout);

// Sends SIGTERM to the job and every process in its group. enforce_deadline
// sends SIGKILL if any of them is still running 10 seconds later.
void stop_job(RunningJob &job);

// Stops or kills the job if its deadline has passed and it is still running.
void enforce_deadline(RunningJob &job);

// Reads up to 64 KiB of output. Returns an empty string and closes output at
// end of file or after printing an error. Blocks if there is nothing to read.
std::string read_output(RunningJob &job);

// Returns how many bytes of output are waiting to be read.
int output_waiting(const RunningJob &job);

// Returns whether the job is over. Once its first process exits, reaps it and
// sets exit_code: 128 plus the signal number if a signal killed it, or 124 if
// it timed out. A stopped job is over only when its whole group has exited or
// been sent SIGKILL.
bool job_ended(RunningJob &job);
