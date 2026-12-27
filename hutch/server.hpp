#pragma once

#include "common/protocol.hpp"

#include <map>
#include <optional>
#include <sqlite3.h>
#include <string>
#include <vector>

using Scripts = std::map<std::string, std::vector<std::string>>;

std::optional<Scripts> load_scripts(const char *path);
std::string unknown_script(const Scripts &scripts, const std::string &name);

struct Settings {
  std::chrono::seconds client_timeout{5};
  std::chrono::seconds worker_timeout{heartbeat_interval * 3};
  std::chrono::seconds lease_duration{60};
  std::chrono::seconds wake_retry{60};
  std::chrono::seconds wake_timeout{default_wake_timeout};
  std::chrono::seconds idle_timeout{1200};
  int max_retries = 2;
  // Program to run when a job finishes or fails, or null.
  const char *notify = nullptr;
};

int run_server(int listener, const char *token, const char *wol_addr,
               sqlite3 *db, const Scripts &scripts, const std::string &logs_dir,
               const Settings &settings);
