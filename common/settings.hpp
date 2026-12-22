#pragma once

#include <charconv>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string_view>

inline bool read_setting(const char *name, int &value, int minimum = 1) {
  const char *text = std::getenv(name);
  if (!text) {
    return true;
  }
  const char *end = text + std::string_view(text).size();
  auto result = std::from_chars(text, end, value);
  if (result.ec != std::errc{} || result.ptr != end || value < minimum) {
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
