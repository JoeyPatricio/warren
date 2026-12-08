#include "common/protocol.hpp"

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <memory>
#include <netinet/in.h>
#include <optional>
#include <sqlite3.h>
#include <string>
#include <sys/socket.h>
#include <vector>

using Scripts = std::map<std::string, std::vector<std::string>>;

int create_jobs_table(sqlite3 *db);
std::optional<Scripts> load_scripts(const char *path);
int run_server(int listener, const char *token, const char *wol_addr,
               sqlite3 *db, const Scripts &scripts);

int main() {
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
  sockaddr_in serverAddress{};
  serverAddress.sin_family = AF_INET;
  serverAddress.sin_port = htons(default_port);
  serverAddress.sin_addr.s_addr = INADDR_ANY;
  if (bind(fd, (struct sockaddr *)&serverAddress, sizeof(serverAddress)) < 0) {
    std::perror("bind");
    return 1;
  }
  if (listen(fd, SOMAXCONN) < 0) {
    std::perror("listen");
    return 1;
  }
  return run_server(fd, token, wol_addr, db.get(), *scripts) == 0 ? 0 : 1;
}
