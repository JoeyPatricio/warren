#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

constexpr std::uint16_t default_port = 7420;
constexpr std::uint8_t protocol_version = 1;
constexpr std::size_t max_payload = 1 << 20;
// Shared so Hutch can time out a worker that stops sending heartbeats.
constexpr std::chrono::seconds heartbeat_interval{5};
// How long Hutch holds a Wake reply waiting for Register. Shared so Thump
// waits longer than Hutch does.
constexpr std::chrono::seconds default_wake_timeout{120};

// The most days one History request can cover.
constexpr int max_history_days = 90;

// These values go on the wire: append new ones, never renumber. A frame from a
// newer release can hold a value not listed here.
enum class MessageType : std::uint8_t {
  Reply = 1,   // Reply, then a body that depends on the request
  Ping,        // empty
  Wake,        // u8, 1 to hold, then an optional u32 timeout in seconds, 0 to
               // not wait. Ok body: u8, 1 if a worker was already registered
  Submit,      // JobSpec, u8 Queue, then optional u32 time limit in seconds,
               // u8, 1 to wait for a free GPU, and u8, 1 to fail the job the
               // first time it's lost. Ok body: u64 job ID
  ListScripts, // empty. Ok body: string list of names
  Hello,       // string token. Must be the first frame on a connection
  Register,    // u32 count, u64 job IDs the worker holds. Sent after Hello
  Heartbeat,   // empty. Sent by the worker every heartbeat interval
  JobAssign,   // u64 job ID, JobSpec, then optional u32 time limit in seconds
               // and u8, 1 if it needs a free GPU. Sent by Hutch to the worker
  JobFinish,   // u64 job ID, u8 exit code. Sent by the worker
  Status,      // u64 job ID, 0 for recent jobs. Ok body: u8 awake, u64 hold
               // start, u32 count, statuses, string list of their reasons
  Cancel,      // u64 job ID. Ok body: empty
  JobCancel,   // u64 job ID. Sent by Hutch to the worker
  Suspend,     // u8, 1 to skip the desk check. Sent by Hutch to the worker
  Sleep,       // empty. Ok body: u8, 1 if no worker was registered
  JobOutput,   // u64 job ID, u64 offset, string bytes. Sent by the worker
  Logs,        // u64 job ID, u64 offset. Ok body: u64 start, u8 1 if the job
               // finished, string bytes
  History,     // u32 count, ascending u64 Unix times. Ok body: u64 seconds
               // awake and u64 seconds busy between each time and the next
};

enum class ReplyCode : std::uint8_t {
  Ok = 0,
  BadRequest,
  NotFound,
  Failed,
  Unauthorized, // Hutch closes the connection after sending this
  Busy,         // the worker is already running a job
  GpuBusy,      // the job needs a free GPU and something else is using it
};

// Hutch resolves a Script job to a Command before queueing it.
enum class JobKind : std::uint8_t {
  Command = 1, // args: executable and its arguments
  Script = 3,  // args: one saved script name. 2 was reserved, don't reuse it
};

// The queue a submitted job waits in.
enum class Queue : std::uint8_t {
  Normal = 1,
  Short,
};

struct Frame {
  MessageType type;
  std::uint32_t request_id;
  std::string payload;
};

enum class Decoded { Frame, NeedMore, Invalid };

std::string encode_frame(MessageType type, std::uint32_t request_id,
                         std::string_view payload);

// On Frame, removes that frame's bytes from the front of buffer. On Invalid,
// the stream cannot be resynchronized and the connection should be closed.
Decoded decode_frame(std::string &buffer, Frame &frame);

struct Writer {
  std::string bytes;

  void put_u8(std::uint8_t value);
  void put_u32(std::uint32_t value);
  void put_u64(std::uint64_t value);
  void put_string(std::string_view value);
  void put_strings(const std::vector<std::string> &values);
};

// After a failed read, later reads return empty values. After reading the whole
// payload, check done() for a request and ok() for a reply.
class Reader {
public:
  explicit Reader(std::string_view payload) : rest(payload) {}

  std::uint8_t get_u8();
  std::uint32_t get_u32();
  std::uint64_t get_u64();
  std::string get_string();
  std::vector<std::string> get_strings();
  // Takes every unread byte.
  std::string get_rest();
  void fail() { failed = true; }
  // True if an optional field follows.
  bool more() const { return !failed && !rest.empty(); }
  // True if every read succeeded.
  bool ok() const { return !failed; }
  // True if every read succeeded and nothing is left over. Refusing extra
  // fields in a request tells a newer sender that they had no effect.
  bool done() const { return !failed && rest.empty(); }

private:
  std::string_view take(std::size_t size);

  std::string_view rest;
  bool failed = false;
};

struct Reply {
  ReplyCode code;
  std::string message;
};

void write_reply(Writer &writer, const Reply &reply);
// Reads a code this release doesn't know as Failed.
Reply read_reply(Reader &reader);

struct JobSpec {
  JobKind kind;
  std::string cwd; // empty selects the worker's default directory
  std::vector<std::string> args;
};

void write_job(Writer &writer, const JobSpec &job);
JobSpec read_job(Reader &reader);

struct JobStatus {
  std::uint64_t id;
  std::string state; // queued, running, done, failed or cancelled
  JobSpec job;       // kind is Command
  // Unix seconds, 0 if the job has not reached that point.
  std::uint64_t queued_at;
  std::uint64_t started_at;
  std::uint64_t finished_at;
  std::optional<std::uint8_t> exit_code; // set if the worker reported one
  // Why the job waits or failed, or empty. Status replies list these after all
  // the statuses, where an older Thump ignores them.
  std::string reason{};
};

void write_job_status(Writer &writer, const JobStatus &status);
JobStatus read_job_status(Reader &reader);
