#pragma once

#include <optional>
#include <string>
#include <string_view>

// Returns the payload after "ok" or prints an error and returns nullopt.
std::optional<std::string> send_command(const char *hutch_addr,
                                        std::string_view command);
