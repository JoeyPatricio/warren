#include "../client.hpp"
#include "commands.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

std::string command_line(const JobSpec &job) {
  std::string line = job.kind == JobKind::Agent ? "--ask" : "";
  for (const std::string &arg : job.args) {
    if (!line.empty()) {
      line += ' ';
    }
    line += arg;
  }
  return line;
}

std::string exit_text(const JobStatus &job) {
  return job.exit_code ? std::to_string(*job.exit_code) : "-";
}

std::string local_time(std::uint64_t seconds) {
  if (seconds == 0) {
    return "-";
  }
  std::time_t time = seconds;
  std::tm local{};
  localtime_r(&time, &local);
  char text[32];
  std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &local);
  return text;
}

std::string age(std::uint64_t seconds) {
  if (seconds == 0) {
    return "-";
  }
  // Hutch's clock may be slightly ahead of this one.
  std::int64_t elapsed = std::max<std::int64_t>(
      0, std::time(nullptr) - static_cast<std::int64_t>(seconds));
  if (elapsed < 60) {
    return std::to_string(elapsed) + "s";
  }
  if (elapsed < 60 * 60) {
    return std::to_string(elapsed / 60) + "m";
  }
  if (elapsed < 24 * 60 * 60) {
    return std::to_string(elapsed / (60 * 60)) + "h";
  }
  return std::to_string(elapsed / (24 * 60 * 60)) + "d";
}

void print_list(const std::vector<JobStatus> &jobs) {
  std::cout << std::left << std::setw(8) << "ID" << std::setw(11) << "STATE"
            << std::setw(6) << "EXIT" << std::setw(6) << "AGE"
            << "COMMAND\n";
  for (const JobStatus &job : jobs) {
    std::cout << std::setw(8) << job.id << std::setw(11) << job.state
              << std::setw(6) << exit_text(job) << std::setw(6)
              << age(job.queued_at) << command_line(job.job) << "\n";
  }
}

void print_job(const JobStatus &job) {
  std::cout << "Job       " << job.id << "\n"
            << "State     " << job.state << "\n"
            << "Exit      " << exit_text(job) << "\n"
            << "Cwd       " << (job.job.cwd.empty() ? "-" : job.job.cwd) << "\n"
            << "Queued    " << local_time(job.queued_at) << "\n"
            << "Started   " << local_time(job.started_at) << "\n"
            << "Finished  " << local_time(job.finished_at) << "\n"
            << "Command   " << command_line(job.job) << "\n";
}

int run_status(const Context &context, const Args &args) {
  std::uint64_t id = 0;
  bool valid = args.size() <= 1;
  if (args.size() == 1) {
    const char *end = args[0].data() + args[0].size();
    valid = std::from_chars(args[0].data(), end, id).ptr == end && id != 0;
  }
  if (!valid) {
    std::cerr << "Usage: thump status [id]\n";
    return 2;
  }
  Writer request;
  request.put_u64(id);
  std::optional<std::string> body = send_command(
      context.hutch_addr, context.token, MessageType::Status, request.bytes);
  if (!body) {
    return 1;
  }
  Reader reply(*body);
  bool awake = reply.get_u8() != 0;
  std::uint64_t held_since = reply.get_u64();
  std::uint32_t count = reply.get_u32();
  std::vector<JobStatus> jobs;
  // Every status takes more than a byte, so a corrupt count stops early and
  // fails the reader.
  for (std::uint32_t i = 0; i < count && i < body->size(); ++i) {
    jobs.push_back(read_job_status(reply));
  }
  if (!reply.done() || (id != 0 && jobs.size() != 1)) {
    std::cerr << "Hutch sent an invalid reply\n";
    return 1;
  }
  if (id == 0) {
    std::cout << "Workstation: " << (awake ? "awake" : "asleep");
    if (held_since != 0) {
      std::cout << ", held since " << local_time(held_since);
    }
    std::cout << "\n\n";
    print_list(jobs);
  } else {
    print_job(jobs[0]);
  }
  return 0;
}
