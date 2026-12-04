#pragma once

#include "common/protocol.hpp"

#include <optional>
#include <string>
#include <string_view>

// Returns the body of an Ok reply, or prints an error and returns nullopt.
std::optional<std::string> send_command(const char *hutch_addr,
                                        MessageType type,
                                        std::string_view payload = {});
