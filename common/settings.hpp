#pragma once

#include <charconv>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string_view>

inline bool parse_int(std::string_view text, int &value, int minimum = 1) {
  const char *end = text.data() + text.size();
  auto result = std::from_chars(text.data(), end, value);
  return result.ec == std::errc{} && result.ptr == end && value >= minimum;
}

inline bool read_setting(const char *name, int &value, int minimum = 1) {
  const char *text = std::getenv(name);
  if (!text) {
    return true;
  }
  if (!parse_int(text, value, minimum)) {
    std::cerr << name << " must be an integer >= " << minimum << "\n";
    return false;
  }
  return true;
}

inline bool read_setting(const char *name, std::chrono::seconds &value) {
  int seconds = value.count();
  if (!read_setting(name, seconds)) {
    return false;
  }
  value = std::chrono::seconds(seconds);
  return true;
}
