#pragma once

#include <string_view>
#include <vector>

struct Context {
  const char *hutch_addr;
  const char *token;
};

using Args = std::vector<std::string_view>;

// Handlers return 2 for usage errors and 1 for runtime failures.
int run_wake(const Context &context, const Args &args);
int run_sleep(const Context &context, const Args &args);
int run_submit(const Context &context, const Args &args);
int run_ping(const Context &context, const Args &args);
int run_status(const Context &context, const Args &args);
int run_cancel(const Context &context, const Args &args);
int run_logs(const Context &context, const Args &args);
