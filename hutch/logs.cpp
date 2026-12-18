#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <iostream>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <unistd.h>

namespace fs = std::filesystem;

// A job's log is split into files named after the offset of their first byte,
// so dropping the oldest keeps the end of a long log. At most 16 MiB a job.
constexpr std::size_t segment_size = 4 << 20;
constexpr std::size_t max_segments = 4;

// Skips bytes already stored, which the worker sends again after a reconnect.
// Returns -1 after printing why if the rest could not be stored.
int store_output(const std::string &logs_dir, std::uint64_t job_id,
                 std::uint64_t offset, std::string_view bytes) {
  fs::path dir = fs::path(logs_dir) / std::to_string(job_id);
  std::error_code error;
  fs::create_directories(dir, error);
  std::set<std::uint64_t> segments;
  for (fs::directory_iterator file(dir, error), end; !error && file != end;
       file.increment(error)) {
    segments.insert(std::stoull(file->path().filename().string()));
  }
  std::uint64_t start = offset;
  std::uint64_t size = 0;
  if (!error && !segments.empty()) {
    start = *segments.rbegin();
    size = fs::file_size(dir / std::to_string(start), error);
  }
  if (error) {
    std::cerr << "Could not read " << dir << ": " << error.message() << "\n";
    return -1;
  }
  std::uint64_t stored = start + size;
  if (offset < stored) {
    bytes.remove_prefix(std::min<std::uint64_t>(bytes.size(), stored - offset));
    offset = stored;
  }
  if (bytes.empty()) {
    return 0;
  }
  // A gap means an earlier write failed. A new file keeps the offsets right.
  if (offset > stored || size + bytes.size() > segment_size) {
    start = offset;
  }
  segments.insert(start);

  fs::path path = dir / std::to_string(start);
  int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
  if (fd < 0) {
    std::cerr << "Could not open " << path << ": " << std::strerror(errno)
              << "\n";
    return -1;
  }
  while (!bytes.empty()) {
    ssize_t written = write(fd, bytes.data(), bytes.size());
    if (written < 0) {
      std::cerr << "Could not write " << path << ": " << std::strerror(errno)
                << "\n";
      close(fd);
      if (start == offset) {
        fs::remove(path, error);
      }
      return -1;
    }
    bytes.remove_prefix(written);
  }
  close(fd);
  if (segments.size() > max_segments) {
    fs::remove(dir / std::to_string(*segments.begin()), error);
    if (error) {
      std::cerr << "Could not trim " << dir << ": " << error.message() << "\n";
    }
  }
  return 0;
}

// A retried job starts again at offset 0, so its old log has to go first.
int clear_log(const std::string &logs_dir, std::uint64_t job_id) {
  fs::path dir = fs::path(logs_dir) / std::to_string(job_id);
  std::error_code error;
  fs::remove_all(dir, error);
  if (error) {
    std::cerr << "Could not clear " << dir << ": " << error.message() << "\n";
    return -1;
  }
  return 0;
}
