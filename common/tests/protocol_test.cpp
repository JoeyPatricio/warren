#include "common/protocol.hpp"

#include <iostream>

int failures = 0;

void check(bool ok, const char *what) {
  if (!ok) {
    std::cerr << "FAIL: " << what << "\n";
    ++failures;
  }
}

std::string header(std::uint32_t length, std::uint8_t version,
                   std::uint8_t type) {
  Writer writer;
  writer.put_u32(length);
  writer.put_u8(version);
  writer.put_u8(type);
  writer.put_u32(0);
  return writer.bytes;
}

int main() {
  Writer writer;
  write_job(writer, {JobKind::Command, "/srv", {"./bench", "", "--threads"}});
  std::string stream = encode_frame(MessageType::Submit, 7, writer.bytes) +
                       encode_frame(MessageType::Ping, 8, "");

  // One byte at a time, as a slow TCP stream could deliver it.
  std::string buffer;
  Frame frame;
  size_t sent = 0;
  while (sent < stream.size()) {
    buffer += stream[sent++];
    if (decode_frame(buffer, frame) == Decoded::Frame) {
      break;
    }
  }
  check(frame.type == MessageType::Submit && frame.request_id == 7,
        "first frame header");
  Reader reader(frame.payload);
  JobSpec job = read_job(reader);
  check(reader.done() && job.kind == JobKind::Command && job.cwd == "/srv" &&
            job.args == std::vector<std::string>{"./bench", "", "--threads"},
        "job round trip");

  // The second frame arrives merged into one read.
  buffer += stream.substr(sent);
  check(decode_frame(buffer, frame) == Decoded::Frame &&
            frame.type == MessageType::Ping && frame.payload.empty() &&
            buffer.empty(),
        "merged second frame");

  buffer = header(0xffffffff, protocol_version, 1).substr(0, 4);
  check(decode_frame(buffer, frame) == Decoded::Invalid,
        "oversized length rejected from 4 bytes");
  buffer = header(6, protocol_version + 1, 1);
  check(decode_frame(buffer, frame) == Decoded::Invalid, "bad version");
  buffer = header(6, protocol_version, 0);
  check(decode_frame(buffer, frame) == Decoded::Invalid, "unknown type");

  Writer truncated;
  truncated.put_u32(5);
  truncated.bytes += "abc";
  Reader short_reader(truncated.bytes);
  short_reader.get_string();
  check(!short_reader.done(), "truncated string fails");

  Writer bad_kind;
  bad_kind.put_u8(0);
  bad_kind.put_string("");
  bad_kind.put_strings({});
  Reader kind_reader(bad_kind.bytes);
  read_job(kind_reader);
  check(!kind_reader.done(), "unknown job kind fails");

  return failures == 0 ? 0 : 1;
}
