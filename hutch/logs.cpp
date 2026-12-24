#include "queue.hpp"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

// A job's log is split into files named after the offset of their first byte,
// so dropping the oldest keeps the end of a long log. At most 16 MiB a job.
constexpr std::size_t segment_size = 4 << 20;
constexpr std::size_t max_segments = 4;
// The most output one Logs reply carries.
constexpr std::size_t max_log_read = 512 * 1024;

// How long a log is kept after its job finished, in seconds.
constexpr std::uint64_t log_retention = 7 * 24 * 60 * 60;

// Job directories are named after the job's ID, and their segments after an
// offset. Skips any other file.
std::set<std::uint64_t> list_numbers(const fs::path &dir,
                                     std::error_code &error) {
  std::set<std::uint64_t> numbers;
  for (fs::directory_iterator file(dir, error), end; !error && file != end;
       file.increment(error)) {
    std::string name = file->path().filename().string();
    const char *last = name.data() + name.size();
    std::uint64_t number = 0;
    auto result = std::from_chars(name.data(), last, number);
    if (result.ec == std::errc{} && result.ptr == last) {
      numbers.insert(number);
    }
  }
  return numbers;
}

// Skips bytes already stored, which the worker sends again after a reconnect.
// Returns -1 after printing why if the rest could not be stored.
int store_output(const std::string &logs_dir, std::uint64_t job_id,
                 std::uint64_t offset, std::string_view bytes) {
  fs::path dir = fs::path(logs_dir) / std::to_string(job_id);
  std::error_code error;
  fs::create_directories(dir, error);
  std::set<std::uint64_t> segments;
  if (!error) {
    segments = list_numbers(dir, error);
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

// Reads output from offset on. Moves offset to where bytes really starts: later
// if that output was not kept, or back to the start if the log was cleared.
// Leaves bytes empty at the end of the log. Returns -1 after printing why.
int read_log(const std::string &logs_dir, std::uint64_t job_id,
             std::uint64_t &offset, std::string &bytes) {
  bytes.clear();
  fs::path dir = fs::path(logs_dir) / std::to_string(job_id);
  std::error_code error;
  std::set<std::uint64_t> segments = list_numbers(dir, error);
  if (error == std::errc::no_such_file_or_directory ||
      (!error && segments.empty())) {
    offset = 0;
    return 0;
  }
  std::uint64_t end = 0;
  if (!error) {
    std::uint64_t last = *segments.rbegin();
    end = last + fs::file_size(dir / std::to_string(last), error);
  }
  if (error) {
    std::cerr << "Could not read " << dir << ": " << error.message() << "\n";
    return -1;
  }
  if (offset == end) {
    return 0;
  }
  if (offset > end) {
    offset = 0;
  }
  // The last segment that starts at or before offset, unless offset is past
  // its end or no segment goes back that far.
  auto next = segments.upper_bound(offset);
  std::uint64_t start = next == segments.begin() ? *next : *std::prev(next);
  if (start < offset && next != segments.end()) {
    std::uint64_t size = fs::file_size(dir / std::to_string(start), error);
    if (!error && offset >= start + size) {
      start = *next;
    }
  }
  offset = std::max(offset, start);

  fs::path path = dir / std::to_string(start);
  std::ifstream file(path, std::ios::binary);
  file.seekg(offset - start);
  bytes.resize(max_log_read);
  file.read(bytes.data(), bytes.size());
  bytes.resize(file.gcount());
  if (bytes.empty()) {
    std::cerr << "Could not read " << path << "\n";
    return -1;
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

// Goes by when the job finished, since a running job can be quiet for days.
void delete_old_logs(sqlite3 *db, const std::string &logs_dir) {
  std::error_code error;
  std::set<std::uint64_t> job_ids = list_numbers(logs_dir, error);
  if (error) {
    // Missing until the first job prints something.
    if (error != std::errc::no_such_file_or_directory) {
      std::cerr << "Could not read " << logs_dir << ": " << error.message()
                << "\n";
    }
    return;
  }
  std::uint64_t now = std::time(nullptr);
  for (std::uint64_t id : job_ids) {
    std::optional<std::vector<JobStatus>> jobs = read_jobs(db, id);
    if (!jobs || jobs->empty() || jobs->front().finished_at == 0 ||
        jobs->front().finished_at + log_retention > now) {
      continue;
    }
    if (clear_log(logs_dir, id) == 0) {
      std::cout << "Deleted the old log of job " << id << "\n";
    }
  }
}
