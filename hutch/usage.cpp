#include "usage.hpp"

#include <iostream>
#include <memory>

// How often a period in progress is saved.
constexpr std::chrono::seconds save_interval{60};

// Uses the steady clock, since a Pi without a clock battery can jump hours ahead
// once it reaches a time server.
int save_end(sqlite3 *db, const UsagePeriod &period) {
  auto length = std::chrono::duration_cast<std::chrono::seconds>(
      std::chrono::steady_clock::now() - period.started);
  sqlite3_stmt *handle = nullptr;
  int rc = sqlite3_prepare_v2(
      db, "UPDATE usage SET EndedAt = StartedAt + ? WHERE ID = ?;", -1, &handle,
      nullptr);
  std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> update(
      handle, sqlite3_finalize);
  if (rc == SQLITE_OK) {
    rc = sqlite3_bind_int64(update.get(), 1, length.count());
  }
  if (rc == SQLITE_OK) {
    rc = sqlite3_bind_int64(update.get(), 2, *period.id);
  }
  if (rc == SQLITE_OK) {
    rc = sqlite3_step(update.get());
  }
  return rc == SQLITE_DONE ? 0 : -1;
}

int start_period(sqlite3 *db, UsagePeriod &period) {
  sqlite3_stmt *handle = nullptr;
  int rc = sqlite3_prepare_v2(
      db,
      "INSERT INTO usage (Kind, StartedAt, EndedAt) VALUES (?, "
      "CAST(strftime('%s', 'now') AS INTEGER), "
      "CAST(strftime('%s', 'now') AS INTEGER));",
      -1, &handle, nullptr);
  std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> insert(
      handle, sqlite3_finalize);
  if (rc == SQLITE_OK) {
    rc = sqlite3_bind_text(insert.get(), 1, period.kind, -1, SQLITE_STATIC);
  }
  if (rc == SQLITE_OK) {
    rc = sqlite3_step(insert.get());
  }
  if (rc != SQLITE_DONE) {
    return -1;
  }
  period.id = sqlite3_last_insert_rowid(db);
  period.started = std::chrono::steady_clock::now();
  period.saved = period.started;
  return 0;
}

void track_period(sqlite3 *db, UsagePeriod &period, bool active) {
  int result = 0;
  if (active && !period.id) {
    result = start_period(db, period);
  } else if (!active && period.id) {
    result = save_end(db, period);
    period.id.reset();
  } else if (active &&
             std::chrono::steady_clock::now() - period.saved >= save_interval) {
    result = save_end(db, period);
    period.saved = std::chrono::steady_clock::now();
  }
  if (result < 0) {
    std::cerr << "Could not record " << period.kind
              << " time: " << sqlite3_errmsg(db) << "\n";
  }
}

std::optional<Usage> read_usage(sqlite3 *db, std::uint64_t start,
                                std::uint64_t end) {
  sqlite3_stmt *handle = nullptr;
  int rc = sqlite3_prepare_v2(
      db,
      "SELECT SUM(Length * (Kind = 'awake')), SUM(Length * (Kind = 'busy')) "
      "FROM (SELECT Kind, MIN(EndedAt, ?2) - MAX(StartedAt, ?1) AS Length "
      "FROM usage WHERE EndedAt > ?1 AND StartedAt < ?2);",
      -1, &handle, nullptr);
  std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> select(
      handle, sqlite3_finalize);
  if (rc == SQLITE_OK) {
    rc = sqlite3_bind_int64(select.get(), 1, start);
  }
  if (rc == SQLITE_OK) {
    rc = sqlite3_bind_int64(select.get(), 2, end);
  }
  if (rc == SQLITE_OK) {
    rc = sqlite3_step(select.get());
  }
  if (rc != SQLITE_ROW) {
    std::cerr << "Could not read the history: " << sqlite3_errmsg(db) << "\n";
    return std::nullopt;
  }
  // NULL, for no periods at all, reads as 0.
  return Usage{
      static_cast<std::uint64_t>(sqlite3_column_int64(select.get(), 0)),
      static_cast<std::uint64_t>(sqlite3_column_int64(select.get(), 1))};
}
