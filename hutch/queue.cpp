#include "queue.hpp"

#include <algorithm>
#include <iostream>
#include <iterator>
#include <memory>
#include <string_view>
#include <utility>

int create_jobs_table(sqlite3 *db) {
  // migrations[i] upgrades a database at user_version i. Append new ones.
  const char *migrations[] = {
      // AUTOINCREMENT keeps the ID of a deleted job from being reused.
      "CREATE TABLE IF NOT EXISTS jobs ("
      "ID INTEGER PRIMARY KEY AUTOINCREMENT, "
      "Kind TEXT NOT NULL CHECK (Kind IN ('command', 'agent')), "
      "Job BLOB NOT NULL, "
      "Cwd TEXT, "
      "State TEXT NOT NULL DEFAULT 'queued' CHECK (State IN "
      "('queued', 'running', 'done', 'failed', 'cancelled')));",
      // Unix seconds.
      "ALTER TABLE jobs ADD COLUMN QueuedAt INTEGER; "
      "ALTER TABLE jobs ADD COLUMN StartedAt INTEGER; "
      "ALTER TABLE jobs ADD COLUMN FinishedAt INTEGER; "
      "ALTER TABLE jobs ADD COLUMN ExitCode INTEGER;",
      // Times the job was lost and requeued.
      "ALTER TABLE jobs ADD COLUMN Retries INTEGER NOT NULL DEFAULT 0;",
      "ALTER TABLE jobs ADD COLUMN Queue TEXT NOT NULL DEFAULT 'normal' "
      "CHECK (Queue IN ('short', 'normal'));",
      // Seconds the job may run, 0 for no limit.
      "ALTER TABLE jobs ADD COLUMN Timeout INTEGER NOT NULL DEFAULT 0;",
      // 1 if the job needs a free GPU.
      "ALTER TABLE jobs ADD COLUMN Gpu INTEGER NOT NULL DEFAULT 0;",
  };
  sqlite3_stmt *handle = nullptr;
  int rc = sqlite3_prepare_v2(db, "PRAGMA user_version;", -1, &handle, nullptr);
  std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> select(
      handle, sqlite3_finalize);
  if (rc == SQLITE_OK) {
    rc = sqlite3_step(select.get());
  }
  if (rc != SQLITE_ROW) {
    std::cerr << "Could not read the schema version: " << sqlite3_errmsg(db)
              << "\n";
    return -1;
  }
  int version = sqlite3_column_int(select.get(), 0);
  if (version > static_cast<int>(std::size(migrations))) {
    std::cerr << "The database is from a newer Hutch\n";
    return -1;
  }
  for (int i = version; i < static_cast<int>(std::size(migrations)); ++i) {
    // On an error Hutch exits, and closing the database rolls back.
    std::string sql = std::string("BEGIN; ") + migrations[i] +
                      " PRAGMA user_version = " + std::to_string(i + 1) +
                      "; COMMIT;";
    if (sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) != SQLITE_OK) {
      std::cerr << "Could not upgrade the jobs table: " << sqlite3_errmsg(db)
                << "\n";
      return -1;
    }
  }
  return 0;
}

std::optional<std::int64_t> queue_job(sqlite3 *db, const char *kind,
                                      const char *queue, const std::string &cwd,
                                      const std::vector<std::string> &job,
                                      std::uint32_t timeout, bool gpu) {
  std::string encoded;
  for (const std::string &arg : job) {
    encoded += arg;
    encoded += '\0';
  }
  sqlite3_stmt *handle = nullptr;
  int rc = sqlite3_prepare_v2(
      db,
      "INSERT INTO jobs (Kind, Job, Cwd, Queue, Timeout, Gpu, QueuedAt) "
      "VALUES (?, ?, ?, ?, ?, ?, CAST(strftime('%s', 'now') AS INTEGER));",
      -1, &handle, nullptr);
  std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> insert(
      handle, sqlite3_finalize);
  if (rc == SQLITE_OK) {
    rc = sqlite3_bind_text(insert.get(), 1, kind, -1, SQLITE_STATIC);
  }
  if (rc == SQLITE_OK) {
    rc = sqlite3_bind_blob(insert.get(), 2, encoded.data(), encoded.size(),
                           SQLITE_STATIC);
  }
  if (rc == SQLITE_OK && !cwd.empty()) {
    rc = sqlite3_bind_text(insert.get(), 3, cwd.data(), cwd.size(),
                           SQLITE_STATIC);
  }
  if (rc == SQLITE_OK) {
    rc = sqlite3_bind_text(insert.get(), 4, queue, -1, SQLITE_STATIC);
  }
  if (rc == SQLITE_OK) {
    rc = sqlite3_bind_int64(insert.get(), 5, timeout);
  }
  if (rc == SQLITE_OK) {
    rc = sqlite3_bind_int(insert.get(), 6, gpu);
  }
  if (rc == SQLITE_OK) {
    rc = sqlite3_step(insert.get());
  }
  if (rc != SQLITE_DONE) {
    std::cerr << "Could not queue job: " << sqlite3_errmsg(db) << "\n";
    return std::nullopt;
  }
  return sqlite3_last_insert_rowid(db);
}

// queue_job ends every argument with a NUL. A cut blob ends without one.
std::vector<std::string> decode_args(sqlite3_stmt *row, int column) {
  std::string_view encoded(
      static_cast<const char *>(sqlite3_column_blob(row, column)),
      sqlite3_column_bytes(row, column));
  std::vector<std::string> args;
  while (!encoded.empty()) {
    std::size_t end = encoded.find('\0');
    args.emplace_back(encoded.substr(0, end));
    encoded = end == std::string_view::npos ? "" : encoded.substr(end + 1);
  }
  return args;
}

std::optional<QueuedJob> next_queued_job(sqlite3 *db, const char *queue,
                                         bool skip_gpu) {
  sqlite3_stmt *handle = nullptr;
  int rc = sqlite3_prepare_v2(db,
                              "SELECT ID, Kind, Job, Cwd, Timeout, Gpu FROM "
                              "jobs WHERE State = 'queued' AND Queue = ? AND "
                              "Gpu <= ? ORDER BY ID LIMIT 1;",
                              -1, &handle, nullptr);
  std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> select(
      handle, sqlite3_finalize);
  if (rc == SQLITE_OK) {
    rc = sqlite3_bind_text(select.get(), 1, queue, -1, SQLITE_STATIC);
  }
  if (rc == SQLITE_OK) {
    rc = sqlite3_bind_int(select.get(), 2, skip_gpu ? 0 : 1);
  }
  if (rc == SQLITE_OK) {
    rc = sqlite3_step(select.get());
  }
  if (rc == SQLITE_DONE) {
    return std::nullopt;
  }
  if (rc != SQLITE_ROW) {
    std::cerr << "Could not read the queue: " << sqlite3_errmsg(db) << "\n";
    return std::nullopt;
  }
  QueuedJob job{
      sqlite3_column_int64(select.get(), 0),
      reinterpret_cast<const char *>(sqlite3_column_text(select.get(), 1)),
      {},
      {},
      static_cast<std::uint32_t>(sqlite3_column_int64(select.get(), 4)),
      sqlite3_column_int(select.get(), 5) != 0};
  if (const unsigned char *cwd = sqlite3_column_text(select.get(), 3)) {
    job.cwd = reinterpret_cast<const char *>(cwd);
  }
  job.args = decode_args(select.get(), 2);
  return job;
}

int set_job_state(sqlite3 *db, std::int64_t id, const char *state,
                  std::optional<std::uint8_t> exit_code) {
  sqlite3_stmt *handle = nullptr;
  // A requeued job loses its start time.
  int rc = sqlite3_prepare_v2(
      db,
      "UPDATE jobs SET State = ?1, "
      "StartedAt = CASE ?1 "
      "WHEN 'running' THEN CAST(strftime('%s', 'now') AS INTEGER) "
      "WHEN 'queued' THEN NULL ELSE StartedAt END, "
      "FinishedAt = CASE WHEN ?1 IN ('done', 'failed', 'cancelled') "
      "THEN CAST(strftime('%s', 'now') AS INTEGER) END, "
      "ExitCode = ?3 WHERE ID = ?2;",
      -1, &handle, nullptr);
  std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> update(
      handle, sqlite3_finalize);
  if (rc == SQLITE_OK) {
    rc = sqlite3_bind_text(update.get(), 1, state, -1, SQLITE_STATIC);
  }
  if (rc == SQLITE_OK) {
    rc = sqlite3_bind_int64(update.get(), 2, id);
  }
  if (rc == SQLITE_OK && exit_code) {
    rc = sqlite3_bind_int(update.get(), 3, *exit_code);
  }
  if (rc == SQLITE_OK) {
    rc = sqlite3_step(update.get());
  }
  if (rc != SQLITE_DONE) {
    std::cerr << "Could not mark job " << id << " " << state << ": "
              << sqlite3_errmsg(db) << "\n";
    return -1;
  }
  return 0;
}

int retry_job(sqlite3 *db, std::int64_t id) {
  sqlite3_stmt *handle = nullptr;
  int rc = sqlite3_prepare_v2(db,
                              "UPDATE jobs SET State = 'queued', StartedAt = "
                              "NULL, Retries = Retries + 1 WHERE ID = ?;",
                              -1, &handle, nullptr);
  std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> update(
      handle, sqlite3_finalize);
  if (rc == SQLITE_OK) {
    rc = sqlite3_bind_int64(update.get(), 1, id);
  }
  if (rc == SQLITE_OK) {
    rc = sqlite3_step(update.get());
  }
  if (rc != SQLITE_DONE) {
    std::cerr << "Could not requeue job " << id << ": " << sqlite3_errmsg(db)
              << "\n";
    return -1;
  }
  return 0;
}

int reconcile_jobs(sqlite3 *db, const std::vector<std::uint64_t> &held,
                   int max_retries) {
  sqlite3_stmt *handle = nullptr;
  int rc = sqlite3_prepare_v2(db,
                              "SELECT ID, State = 'running', Retries FROM jobs "
                              "WHERE State IN ('queued', 'running');",
                              -1, &handle, nullptr);
  std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> select(
      handle, sqlite3_finalize);
  if (rc == SQLITE_OK) {
    rc = sqlite3_step(select.get());
  }
  struct Unfinished {
    std::int64_t id;
    bool running;
    std::int64_t retries;
  };
  std::vector<Unfinished> jobs;
  for (; rc == SQLITE_ROW; rc = sqlite3_step(select.get())) {
    jobs.push_back({sqlite3_column_int64(select.get(), 0),
                    sqlite3_column_int(select.get(), 1) != 0,
                    sqlite3_column_int64(select.get(), 2)});
  }
  if (rc != SQLITE_DONE) {
    std::cerr << "Could not read unfinished jobs: " << sqlite3_errmsg(db)
              << "\n";
    return -1;
  }
  for (const Unfinished &job : jobs) {
    bool is_held = std::find(held.begin(), held.end(),
                             static_cast<std::uint64_t>(job.id)) != held.end();
    if (is_held && !job.running) {
      // Requeued when its lease expired, but the worker kept it.
      if (set_job_state(db, job.id, "running") < 0) {
        return -1;
      }
      std::cout << "Worker still has job " << job.id << "\n";
    } else if (!is_held && job.running && job.retries < max_retries) {
      if (retry_job(db, job.id) < 0) {
        return -1;
      }
      std::cout << "Requeued lost job " << job.id << ", retry "
                << job.retries + 1 << " of " << max_retries << "\n";
    } else if (!is_held && job.running) {
      if (set_job_state(db, job.id, "failed") < 0) {
        return -1;
      }
      std::cout << "Job " << job.id << " failed: lost " << job.retries + 1
                << " times\n";
    }
  }
  return 0;
}

std::optional<std::vector<JobStatus>> read_jobs(sqlite3 *db, std::int64_t id) {
  // The list cuts each job's args so its reply stays small.
  const char *sql =
      id == 0 ? "SELECT ID, State, Kind, Cwd, substr(Job, 1, 100), QueuedAt, "
                "StartedAt, FinishedAt, ExitCode FROM jobs ORDER BY ID DESC "
                "LIMIT 20;"
              : "SELECT ID, State, Kind, Cwd, Job, QueuedAt, StartedAt, "
                "FinishedAt, ExitCode FROM jobs WHERE ID = ?;";
  sqlite3_stmt *handle = nullptr;
  int rc = sqlite3_prepare_v2(db, sql, -1, &handle, nullptr);
  std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> select(
      handle, sqlite3_finalize);
  if (rc == SQLITE_OK && id != 0) {
    rc = sqlite3_bind_int64(select.get(), 1, id);
  }
  if (rc == SQLITE_OK) {
    rc = sqlite3_step(select.get());
  }
  std::vector<JobStatus> jobs;
  for (; rc == SQLITE_ROW; rc = sqlite3_step(select.get())) {
    sqlite3_stmt *row = select.get();
    auto text = [row](int column) {
      const unsigned char *value = sqlite3_column_text(row, column);
      return value ? std::string(reinterpret_cast<const char *>(value))
                   : std::string();
    };
    JobStatus job{static_cast<std::uint64_t>(sqlite3_column_int64(row, 0)),
                  text(1),
                  {text(2) == "agent" ? JobKind::Agent : JobKind::Command,
                   text(3), decode_args(row, 4)},
                  static_cast<std::uint64_t>(sqlite3_column_int64(row, 5)),
                  static_cast<std::uint64_t>(sqlite3_column_int64(row, 6)),
                  static_cast<std::uint64_t>(sqlite3_column_int64(row, 7)),
                  std::nullopt};
    if (sqlite3_column_type(row, 8) != SQLITE_NULL) {
      job.exit_code = sqlite3_column_int(row, 8);
    }
    jobs.push_back(std::move(job));
  }
  if (rc != SQLITE_DONE) {
    std::cerr << "Could not read jobs: " << sqlite3_errmsg(db) << "\n";
    return std::nullopt;
  }
  return jobs;
}
