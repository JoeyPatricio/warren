#pragma once

#include <cstdint>
#include <optional>
#include <sqlite3.h>
#include <string>
#include <vector>

struct QueuedJob {
  std::int64_t id;
  std::string kind; // "command" or "agent"
  std::string cwd;  // empty selects the worker's default directory
  std::vector<std::string> args;
};

int create_jobs_table(sqlite3 *db);
std::optional<std::int64_t> queue_job(sqlite3 *db, const char *kind,
                                      const std::string &cwd,
                                      const std::vector<std::string> &job);
// Returns the oldest queued job, or nullopt if there is none or after
// printing a database error.
std::optional<QueuedJob> next_queued_job(sqlite3 *db);
int set_job_state(sqlite3 *db, std::int64_t id, const char *state);
