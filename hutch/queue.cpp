#include "queue.hpp"

#include <iostream>
#include <memory>
#include <string_view>

int create_jobs_table(sqlite3 *db) {
  // AUTOINCREMENT keeps the ID of a deleted job from being reused.
  const char *sql = "CREATE TABLE IF NOT EXISTS jobs ("
                    "ID INTEGER PRIMARY KEY AUTOINCREMENT, "
                    "Kind TEXT NOT NULL CHECK (Kind IN ('command', 'agent')), "
                    "Job BLOB NOT NULL, "
                    "Cwd TEXT, "
                    "State TEXT NOT NULL DEFAULT 'queued' CHECK (State IN "
                    "('queued', 'running', 'done', 'failed', 'cancelled')));";
  if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK) {
    std::cerr << "Could not create jobs table: " << sqlite3_errmsg(db) << "\n";
    return -1;
  }
  return 0;
}

std::optional<std::int64_t> queue_job(sqlite3 *db, const char *kind,
                                      const std::string &cwd,
                                      const std::vector<std::string> &job) {
  std::string encoded;
  for (const std::string &arg : job) {
    encoded += arg;
    encoded += '\0';
  }
  sqlite3_stmt *handle = nullptr;
  int rc = sqlite3_prepare_v2(
      db, "INSERT INTO jobs (Kind, Job, Cwd) VALUES (?, ?, ?);", -1, &handle,
      nullptr);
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
    rc = sqlite3_step(insert.get());
  }
  if (rc != SQLITE_DONE) {
    std::cerr << "Could not queue job: " << sqlite3_errmsg(db) << "\n";
    return std::nullopt;
  }
  return sqlite3_last_insert_rowid(db);
}

std::optional<QueuedJob> next_queued_job(sqlite3 *db) {
  sqlite3_stmt *handle = nullptr;
  int rc = sqlite3_prepare_v2(db,
                              "SELECT ID, Kind, Job, Cwd FROM jobs WHERE State "
                              "= 'queued' ORDER BY ID LIMIT 1;",
                              -1, &handle, nullptr);
  std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> select(
      handle, sqlite3_finalize);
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
      {}};
  if (const unsigned char *cwd = sqlite3_column_text(select.get(), 3)) {
    job.cwd = reinterpret_cast<const char *>(cwd);
  }
  // queue_job ends every argument with a NUL.
  std::string_view encoded(
      static_cast<const char *>(sqlite3_column_blob(select.get(), 2)),
      sqlite3_column_bytes(select.get(), 2));
  while (!encoded.empty()) {
    std::size_t end = encoded.find('\0');
    job.args.emplace_back(encoded.substr(0, end));
    encoded = end == std::string_view::npos ? "" : encoded.substr(end + 1);
  }
  return job;
}

int set_job_state(sqlite3 *db, std::int64_t id, const char *state) {
  sqlite3_stmt *handle = nullptr;
  int rc = sqlite3_prepare_v2(db, "UPDATE jobs SET State = ? WHERE ID = ?;", -1,
                              &handle, nullptr);
  std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> update(
      handle, sqlite3_finalize);
  if (rc == SQLITE_OK) {
    rc = sqlite3_bind_text(update.get(), 1, state, -1, SQLITE_STATIC);
  }
  if (rc == SQLITE_OK) {
    rc = sqlite3_bind_int64(update.get(), 2, id);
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
