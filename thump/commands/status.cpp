#include "../client.hpp"
#include "commands.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

std::string command_line(const JobSpec &job) {
  std::string line;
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
              << age(job.queued_at) << command_line(job.job)
              << (job.reason.empty() ? "" : "  (" + job.reason + ")") << "\n";
  }
}

void print_job(const JobStatus &job) {
  std::cout << "Job       " << job.id << "\n"
            << "State     " << job.state << "\n"
            << "Reason    " << (job.reason.empty() ? "-" : job.reason) << "\n"
            << "Exit      " << exit_text(job) << "\n"
            << "Cwd       " << (job.job.cwd.empty() ? "-" : job.job.cwd) << "\n"
            << "Queued    " << local_time(job.queued_at) << "\n"
            << "Started   " << local_time(job.started_at) << "\n"
            << "Finished  " << local_time(job.finished_at) << "\n"
            << "Command   " << command_line(job.job) << "\n";
}

// Returns the size of the UTF-8 character text starts with, or 0 if invalid.
std::size_t utf8_size(std::string_view text) {
  auto byte = [text](std::size_t i) {
    return static_cast<unsigned char>(text[i]);
  };
  unsigned char lead = byte(0);
  std::size_t size = lead < 0x80                    ? 1
                     : lead >= 0xc2 && lead <= 0xdf ? 2
                     : lead >= 0xe0 && lead <= 0xef ? 3
                     : lead >= 0xf0 && lead <= 0xf4 ? 4
                                                    : 0;
  if (size > text.size()) {
    return 0;
  }
  for (std::size_t i = 1; i < size; ++i) {
    if ((byte(i) & 0xc0) != 0x80) {
      return 0;
    }
  }
  // Overlong forms, surrogates and values past U+10FFFF.
  if ((lead == 0xe0 && byte(1) < 0xa0) || (lead == 0xed && byte(1) > 0x9f) ||
      (lead == 0xf0 && byte(1) < 0x90) || (lead == 0xf4 && byte(1) > 0x8f)) {
    return 0;
  }
  return size;
}

// Arguments and paths can hold any bytes. JSON can't, so each invalid one
// becomes U+FFFD.
std::string json_string(std::string_view text) {
  std::string json = "\"";
  while (!text.empty()) {
    std::size_t size = utf8_size(text);
    unsigned char c = text[0];
    if (size == 0) {
      json += "\\ufffd";
      size = 1;
    } else if (c < 0x20) {
      char escape[7];
      std::snprintf(escape, sizeof(escape), "\\u%04x", c);
      json += escape;
    } else {
      if (c == '"' || c == '\\') {
        json += '\\';
      }
      json += text.substr(0, size);
    }
    text.remove_prefix(size);
  }
  return json + '"';
}

std::string json_time(std::uint64_t seconds) {
  return seconds == 0 ? "null" : std::to_string(seconds);
}

std::string json_job(const JobStatus &job) {
  std::string args;
  for (const std::string &arg : job.job.args) {
    args += (args.empty() ? "" : ",") + json_string(arg);
  }
  return "{\"id\":" + std::to_string(job.id) +
         ",\"state\":" + json_string(job.state) + ",\"reason\":" +
         (job.reason.empty() ? "null" : json_string(job.reason)) +
         ",\"exit_code\":" +
         (job.exit_code ? std::to_string(*job.exit_code) : "null") +
         ",\"cwd\":" +
         (job.job.cwd.empty() ? "null" : json_string(job.job.cwd)) +
         ",\"queued_at\":" + json_time(job.queued_at) +
         ",\"started_at\":" + json_time(job.started_at) +
         ",\"finished_at\":" + json_time(job.finished_at) + ",\"args\":[" +
         args + "]}";
}

bool parse_id(std::string_view text, std::uint64_t &id) {
  const char *end = text.data() + text.size();
  auto result = std::from_chars(text.data(), end, id);
  return result.ec == std::errc{} && result.ptr == end && id != 0;
}

std::optional<Status> fetch_status(const Context &context, std::uint64_t id) {
  Writer request;
  request.put_u64(id);
  std::optional<std::string> body = send_command(
      context.hutch_addr, context.token, MessageType::Status, request.bytes);
  if (!body) {
    return std::nullopt;
  }
  Reader reply(*body);
  Status status{reply.get_u8() != 0, reply.get_u64(), {}};
  std::uint32_t count = reply.get_u32();
  std::vector<JobStatus> &jobs = status.jobs;
  // Every status takes more than a byte, so a corrupt count stops early and
  // fails the reader.
  for (std::uint32_t i = 0; i < count && i < body->size(); ++i) {
    jobs.push_back(read_job_status(reply));
  }
  // An older Hutch sends no reasons.
  if (reply.more()) {
    std::vector<std::string> reasons = reply.get_strings();
    for (std::size_t i = 0; i < jobs.size() && i < reasons.size(); ++i) {
      jobs[i].reason = reasons[i];
    }
  }
  if (!reply.ok() || (id != 0 && jobs.size() != 1)) {
    std::cerr << "Hutch sent an invalid reply\n";
    return std::nullopt;
  }
  return status;
}

int run_status(const Context &context, const Args &given) {
  Args args = given;
  auto json_flag = std::find(args.begin(), args.end(), "--json");
  bool json = json_flag != args.end();
  if (json) {
    args.erase(json_flag);
  }
  std::uint64_t id = 0;
  if (args.size() > 1 || (args.size() == 1 && !parse_id(args[0], id))) {
    std::cerr << "Usage: thump status [--json] [id]\n";
    return 2;
  }
  std::optional<Status> status = fetch_status(context, id);
  if (!status) {
    return 1;
  }
  const auto &[awake, held_since, jobs] = *status;
  if (json && id == 0) {
    std::cout << "{\"awake\":" << (awake ? "true" : "false")
              << ",\"held_since\":" << json_time(held_since) << ",\"jobs\":[";
    for (std::size_t i = 0; i < jobs.size(); ++i) {
      std::cout << (i == 0 ? "" : ",") << json_job(jobs[i]);
    }
    std::cout << "]}\n";
  } else if (json) {
    std::cout << json_job(jobs[0]) << "\n";
  } else if (id == 0) {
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
