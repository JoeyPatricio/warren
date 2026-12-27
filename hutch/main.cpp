#include "common/settings.hpp"
#include "queue.hpp"
#include "server.hpp"

#include <arpa/inet.h>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <netinet/in.h>
#include <optional>
#include <sqlite3.h>
#include <string>
#include <string_view>
#include <sys/socket.h>

int main(int argc, char **argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--version") {
    std::cout << "hutch " WARREN_VERSION "\n";
    return 0;
  }
  if (argc > 1) {
    std::cerr << "Usage: hutch [--version]\n";
    return 2;
  }
  std::cout << std::unitbuf;
  const char *token = std::getenv("HUTCH_TOKEN");
  if (token == nullptr || *token == '\0') {
    std::cerr << "HUTCH_TOKEN is not set\n";
    return 1;
  }
  const char *wol_addr = std::getenv("WOL_ADDR");
  if (wol_addr == nullptr) {
    std::cerr << "WOL_ADDR is not set\n";
    return 1;
  }
  const char *scripts_file = std::getenv("SCRIPTS_FILE");
  if (scripts_file == nullptr) {
    std::cerr << "SCRIPTS_FILE is not set\n";
    return 1;
  }
  Settings settings;
  if (!read_setting("HUTCH_CLIENT_TIMEOUT", settings.client_timeout) ||
      !read_setting("HUTCH_WORKER_TIMEOUT", settings.worker_timeout) ||
      !read_setting("HUTCH_LEASE_SECONDS", settings.lease_duration) ||
      !read_setting("HUTCH_WAKE_RETRY", settings.wake_retry) ||
      !read_setting("HUTCH_WAKE_TIMEOUT", settings.wake_timeout) ||
      !read_setting("HUTCH_IDLE_TIMEOUT", settings.idle_timeout) ||
      !read_setting("HUTCH_MAX_RETRIES", settings.max_retries, 0)) {
    return 1;
  }
  if (settings.worker_timeout <= heartbeat_interval ||
      settings.lease_duration <= settings.worker_timeout) {
    std::cerr << "Require " << heartbeat_interval.count()
              << " < HUTCH_WORKER_TIMEOUT < HUTCH_LEASE_SECONDS\n";
    return 1;
  }
  settings.notify = std::getenv("HUTCH_NOTIFY");
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(default_port);
  const char *listen_addr = std::getenv("HUTCH_LISTEN_ADDR");
  if (listen_addr && inet_pton(AF_INET, listen_addr, &address.sin_addr) != 1) {
    std::cerr << "HUTCH_LISTEN_ADDR must be an IPv4 address\n";
    return 1;
  }
  std::optional<Scripts> scripts = load_scripts(scripts_file);
  if (!scripts) {
    return 1;
  }
  const char *state_dir = std::getenv("STATE_DIRECTORY");
  if (state_dir == nullptr) {
    std::cerr << "STATE_DIRECTORY is not set\n";
    return 1;
  }
  std::string db_path = std::string(state_dir) + "/hutch.db";
  sqlite3 *handle = nullptr;
  int opened = sqlite3_open(db_path.c_str(), &handle);
  // sqlite3_open can return a handle even on failure.
  std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(handle, sqlite3_close);
  if (opened != SQLITE_OK) {
    std::cerr << "Could not open " << db_path << ": "
              << sqlite3_errmsg(db.get()) << "\n";
    return 1;
  }
  // SQLite answers with the mode it ended up in, which is not an error when
  // it refuses WAL.
  sqlite3_stmt *pragma = nullptr;
  int rc = sqlite3_prepare_v2(db.get(), "PRAGMA journal_mode = WAL;", -1,
                              &pragma, nullptr);
  std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> journal(
      pragma, sqlite3_finalize);
  if (rc == SQLITE_OK) {
    rc = sqlite3_step(journal.get());
  }
  if (rc != SQLITE_ROW) {
    std::cerr << "Could not set the journal mode: " << sqlite3_errmsg(db.get())
              << "\n";
    return 1;
  }
  std::string mode =
      reinterpret_cast<const char *>(sqlite3_column_text(journal.get(), 0));
  if (mode != "wal") {
    std::cerr << "SQLite kept journal mode " << mode << " instead of wal\n";
    return 1;
  }
  journal.reset();
  if (create_jobs_table(db.get()) < 0) {
    return 1;
  }
  int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    std::perror("socket");
    return 1;
  }
  int reuse = 1;
  if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0) {
    std::perror("setsockopt(SO_REUSEADDR)");
    return 1;
  }
  if (bind(fd, (struct sockaddr *)&address, sizeof(address)) < 0) {
    std::perror("bind");
    return 1;
  }
  if (listen(fd, SOMAXCONN) < 0) {
    std::perror("listen");
    return 1;
  }
  std::string logs_dir = std::string(state_dir) + "/logs";
  return run_server(fd, token, wol_addr, db.get(), *scripts, logs_dir,
                    settings) == 0
             ? 0
             : 1;
}
