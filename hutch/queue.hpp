#pragma once

#include "common/protocol.hpp"

#include <cstdint>
#include <optional>
#include <sqlite3.h>
#include <string>
#include <vector>

struct QueuedJob {
  std::int64_t id;
  std::string cwd; // empty selects the worker's default directory
  std::vector<std::string> args;
  std::uint32_t timeout; // seconds, 0 for no limit
  bool gpu;              // needs a free GPU
};

int create_jobs_table(sqlite3 *db);
// queue is "short" or "normal".
std::optional<std::int64_t> queue_job(sqlite3 *db, const char *queue,
                                      const std::string &cwd,
                                      const std::vector<std::string> &job,
                                      std::uint32_t timeout, bool gpu,
                                      bool no_retry);
// Returns the oldest queued job in queue ("short" or "normal"), or nullopt if
// there is none or after printing a database error. Skips jobs that need the
// GPU if skip_gpu is set.
std::optional<QueuedJob> next_queued_job(sqlite3 *db, const char *queue,
                                         bool skip_gpu = false);
// Replaces the job's exit code and reason too. reason says why it is queued
// again or failed.
int set_job_state(sqlite3 *db, std::int64_t id, const char *state,
                  std::optional<std::uint8_t> exit_code = std::nullopt,
                  const std::string &reason = {});
// Marks the jobs in held running if they were requeued or failed as lost, since
// the worker has them. Every running job not in held was lost: it is requeued,
// or fails once it has been lost too often. Returns the IDs of the jobs that
// failed, or nullopt after printing a database error.
std::optional<std::vector<std::int64_t>>
reconcile_jobs(sqlite3 *db, const std::vector<std::uint64_t> &held,
               int max_retries);
// Returns the job with this ID, or the 20 most recent jobs newest first if id
// is 0. Returns nullopt after printing a database error.
std::optional<std::vector<JobStatus>> read_jobs(sqlite3 *db, std::int64_t id);
