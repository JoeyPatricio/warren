#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <sqlite3.h>

// A stretch of time the workstation is awake or busy, saved while it lasts.
struct UsagePeriod {
  const char *kind;                              // "awake" or "busy"
  std::optional<std::int64_t> id = std::nullopt; // unset between periods
  std::chrono::steady_clock::time_point started{};
  std::chrono::steady_clock::time_point saved{};
};

struct Usage {
  std::uint64_t awake; // seconds
  std::uint64_t busy;
};

// Starts, extends or ends the period. Extending saves once a minute, so that is
// the most a Hutch crash loses. Prints any database error.
void track_period(sqlite3 *db, UsagePeriod &period, bool active);
// Returns the usage between two Unix times, or nullopt after printing a
// database error.
std::optional<Usage> read_usage(sqlite3 *db, std::uint64_t start,
                                std::uint64_t end);
