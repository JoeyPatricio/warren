#include "protocol.hpp"

namespace {

constexpr std::size_t length_size = 4;
constexpr std::size_t header_size = 10;
constexpr std::size_t min_length = header_size - length_size;

void put_be(std::string &out, std::uint64_t value, int size) {
  for (int shift = 8 * (size - 1); shift >= 0; shift -= 8) {
    out += static_cast<char>((value >> shift) & 0xff);
  }
}

std::uint64_t get_be(std::string_view in, int size) {
  std::uint64_t value = 0;
  for (int i = 0; i < size; ++i) {
    value = (value << 8) | static_cast<unsigned char>(in[i]);
  }
  return value;
}

// No default case, so -Wswitch flags any enum value missing here.
bool known_type(std::uint8_t value) {
  switch (static_cast<MessageType>(value)) {
  case MessageType::Reply:
  case MessageType::Ping:
  case MessageType::Wake:
  case MessageType::Submit:
  case MessageType::ListScripts:
  case MessageType::Hello:
  case MessageType::Register:
  case MessageType::Heartbeat:
  case MessageType::JobAssign:
  case MessageType::JobFinish:
  case MessageType::Status:
  case MessageType::Cancel:
  case MessageType::JobCancel:
  case MessageType::Suspend:
  case MessageType::Sleep:
  case MessageType::JobOutput:
  case MessageType::Logs:
    return true;
  }
  return false;
}

bool known_code(std::uint8_t value) {
  switch (static_cast<ReplyCode>(value)) {
  case ReplyCode::Ok:
  case ReplyCode::BadRequest:
  case ReplyCode::NotFound:
  case ReplyCode::Failed:
  case ReplyCode::Unauthorized:
  case ReplyCode::Busy:
    return true;
  }
  return false;
}

bool known_kind(std::uint8_t value) {
  switch (static_cast<JobKind>(value)) {
  case JobKind::Command:
  case JobKind::Agent:
  case JobKind::Script:
    return true;
  }
  return false;
}

} // namespace

std::string encode_frame(MessageType type, std::uint32_t request_id,
                         std::string_view payload) {
  std::string frame;
  frame.reserve(header_size + payload.size());
  put_be(frame, min_length + payload.size(), 4);
  frame += static_cast<char>(protocol_version);
  frame += static_cast<char>(type);
  put_be(frame, request_id, 4);
  frame += payload;
  return frame;
}

Decoded decode_frame(std::string &buffer, Frame &frame) {
  if (buffer.size() < length_size) {
    return Decoded::NeedMore;
  }
  // Checked before the rest arrives, so a garbage length never waits on
  // or allocates a huge buffer.
  std::uint64_t length = get_be(buffer, 4);
  if (length < min_length || length > min_length + max_payload) {
    return Decoded::Invalid;
  }
  if (buffer.size() < header_size) {
    return Decoded::NeedMore;
  }
  std::uint8_t version = buffer[4];
  std::uint8_t type = buffer[5];
  if (version != protocol_version || !known_type(type)) {
    return Decoded::Invalid;
  }
  if (buffer.size() < length_size + length) {
    return Decoded::NeedMore;
  }
  frame.type = static_cast<MessageType>(type);
  frame.request_id = get_be(std::string_view(buffer).substr(6), 4);
  frame.payload = buffer.substr(header_size, length - min_length);
  buffer.erase(0, length_size + length);
  return Decoded::Frame;
}

void Writer::put_u8(std::uint8_t value) { bytes += static_cast<char>(value); }

void Writer::put_u32(std::uint32_t value) { put_be(bytes, value, 4); }

void Writer::put_u64(std::uint64_t value) { put_be(bytes, value, 8); }

void Writer::put_string(std::string_view value) {
  put_u32(value.size());
  bytes += value;
}

void Writer::put_strings(const std::vector<std::string> &values) {
  put_u32(values.size());
  for (const std::string &value : values) {
    put_string(value);
  }
}

std::string_view Reader::take(std::size_t size) {
  if (failed || rest.size() < size) {
    failed = true;
    return {};
  }
  std::string_view taken = rest.substr(0, size);
  rest.remove_prefix(size);
  return taken;
}

std::uint8_t Reader::get_u8() {
  std::string_view in = take(1);
  return in.empty() ? 0 : static_cast<std::uint8_t>(in[0]);
}

std::uint32_t Reader::get_u32() {
  std::string_view in = take(4);
  return in.empty() ? 0 : get_be(in, 4);
}

std::uint64_t Reader::get_u64() {
  std::string_view in = take(8);
  return in.empty() ? 0 : get_be(in, 8);
}

std::string Reader::get_string() { return std::string(take(get_u32())); }

std::string Reader::get_rest() { return std::string(take(rest.size())); }

std::vector<std::string> Reader::get_strings() {
  std::uint32_t count = get_u32();
  std::vector<std::string> values;
  for (std::uint32_t i = 0; i < count && !failed; ++i) {
    values.push_back(get_string());
  }
  return values;
}

void write_reply(Writer &writer, const Reply &reply) {
  writer.put_u8(static_cast<std::uint8_t>(reply.code));
  writer.put_string(reply.message);
}

Reply read_reply(Reader &reader) {
  std::uint8_t code = reader.get_u8();
  if (!known_code(code)) {
    reader.fail();
  }
  return Reply{static_cast<ReplyCode>(code), reader.get_string()};
}

void write_job(Writer &writer, const JobSpec &job) {
  writer.put_u8(static_cast<std::uint8_t>(job.kind));
  writer.put_string(job.cwd);
  writer.put_strings(job.args);
}

JobSpec read_job(Reader &reader) {
  std::uint8_t kind = reader.get_u8();
  if (!known_kind(kind)) {
    reader.fail();
  }
  JobSpec job{static_cast<JobKind>(kind), {}, {}};
  job.cwd = reader.get_string();
  job.args = reader.get_strings();
  return job;
}

void write_job_status(Writer &writer, const JobStatus &status) {
  writer.put_u64(status.id);
  writer.put_string(status.state);
  write_job(writer, status.job);
  writer.put_u64(status.queued_at);
  writer.put_u64(status.started_at);
  writer.put_u64(status.finished_at);
  writer.put_u8(status.exit_code.has_value());
  writer.put_u8(status.exit_code.value_or(0));
}

JobStatus read_job_status(Reader &reader) {
  JobStatus status;
  status.id = reader.get_u64();
  status.state = reader.get_string();
  status.job = read_job(reader);
  status.queued_at = reader.get_u64();
  status.started_at = reader.get_u64();
  status.finished_at = reader.get_u64();
  bool has_exit_code = reader.get_u8() != 0;
  std::uint8_t exit_code = reader.get_u8();
  if (has_exit_code) {
    status.exit_code = exit_code;
  }
  return status;
}
