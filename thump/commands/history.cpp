#include "../client.hpp"
#include "commands.hpp"
#include "common/settings.hpp"

#include <cstdint>
#include <cstdio>
#include <ctime>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// The number of days shown without an argument.
constexpr int default_days = 7;

std::string hours(std::uint64_t seconds) {
  char text[32];
  std::snprintf(text, sizeof(text), "%lluh %02llum",
                static_cast<unsigned long long>(seconds / 3600),
                static_cast<unsigned long long>(seconds / 60 % 60));
  return text;
}

void print_row(const char *name, std::uint64_t awake, std::uint64_t busy) {
  std::printf("%-12s%10s%10s\n", name, hours(awake).c_str(),
              hours(busy).c_str());
}

int run_history(const Context &context, const Args &args) {
  int days = default_days;
  if (args.size() > 1 || (args.size() == 1 && !parse_int(args[0], days)) ||
      days > max_history_days) {
    std::cerr << "Usage: thump history [days], up to " << max_history_days
              << "\n";
    return 2;
  }
  // Each day starts at local midnight. mktime carries days past the ends of
  // the month and finds each day's own UTC offset.
  std::time_t now = std::time(nullptr);
  std::tm today{};
  localtime_r(&now, &today);
  std::vector<std::time_t> midnights;
  for (int i = 0; i <= days; ++i) {
    std::tm day{};
    day.tm_year = today.tm_year;
    day.tm_mon = today.tm_mon;
    day.tm_mday = today.tm_mday - days + 1 + i;
    day.tm_isdst = -1;
    midnights.push_back(std::mktime(&day));
  }
  Writer request;
  request.put_u32(midnights.size());
  for (std::time_t midnight : midnights) {
    request.put_u64(midnight);
  }
  std::optional<std::string> body = send_command(
      context.hutch_addr, context.token, MessageType::History, request.bytes);
  if (!body) {
    return 1;
  }
  Reader reply(*body);
  std::vector<std::uint64_t> awake;
  std::vector<std::uint64_t> busy;
  for (int i = 0; i < days; ++i) {
    awake.push_back(reply.get_u64());
    busy.push_back(reply.get_u64());
  }
  if (!reply.ok()) {
    std::cerr << "Hutch sent an invalid reply\n";
    return 1;
  }
  std::printf("%-12s%10s%10s\n", "DATE", "AWAKE", "BUSY");
  std::uint64_t total_awake = 0;
  std::uint64_t total_busy = 0;
  for (int i = 0; i < days; ++i) {
    std::tm day{};
    localtime_r(&midnights[i], &day);
    char date[32];
    std::strftime(date, sizeof(date), "%Y-%m-%d", &day);
    print_row(date, awake[i], busy[i]);
    total_awake += awake[i];
    total_busy += busy[i];
  }
  print_row("Total", total_awake, total_busy);
  return 0;
}
