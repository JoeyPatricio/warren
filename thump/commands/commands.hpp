#pragma once

#include "common/protocol.hpp"

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

struct Context {
  const char *hutch_addr;
  const char *token;
};

using Args = std::vector<std::string_view>;

struct Status {
  bool awake;
  std::uint64_t held_since; // Unix seconds, 0 if not held
  std::vector<JobStatus> jobs;
};

// Returns false unless text is a job ID, which starts at 1.
bool parse_id(std::string_view text, std::uint64_t &id);
// Asks Hutch for one job, or for the recent ones if id is 0. Returns nullopt
// after printing why it failed.
std::optional<Status> fetch_status(const Context &context, std::uint64_t id);

// Handlers return 2 for usage errors and 1 for runtime failures.
int run_wake(const Context &context, const Args &args);
int run_sleep(const Context &context, const Args &args);
int run_submit(const Context &context, const Args &args);
int run_ping(const Context &context, const Args &args);
int run_status(const Context &context, const Args &args);
int run_cancel(const Context &context, const Args &args);
int run_wait(const Context &context, const Args &args);
int run_history(const Context &context, const Args &args);
int run_logs(const Context &context, const Args &args);
