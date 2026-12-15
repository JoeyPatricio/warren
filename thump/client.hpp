#pragma once

#include "common/protocol.hpp"

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

// Allows time in the backlog for Hutch to expire a client.
constexpr std::chrono::seconds default_reply_timeout{10};

// Sends Hello with the token, then the request. Returns the body of an Ok
// reply, or prints an error and returns nullopt.
std::optional<std::string>
send_command(const char *hutch_addr, const char *token, MessageType type,
             std::string_view payload = {},
             std::chrono::seconds reply_timeout = default_reply_timeout);
