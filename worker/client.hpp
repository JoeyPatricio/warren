#pragma once

#include "common/protocol.hpp"
#include "runner.hpp"

#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>

struct OutputChunk {
  std::uint64_t job_id;
  std::uint64_t offset; // of the first byte in the job's whole output
  std::string bytes;
};

// Outlives each Connection, so a job keeps running while the worker
// reconnects and its exit code reaches Hutch afterwards.
struct WorkerState {
  std::optional<RunningJob> job;
  // Exit codes Hutch has not acknowledged yet, by job ID.
  std::map<std::uint64_t, std::uint8_t> unreported;
  // Output Hutch has not acknowledged yet, oldest first.
  std::deque<OutputChunk> unacked_output;
};

// One authenticated, registered connection to Hutch. The destructor closes
// the socket, so each reconnect starts from a fresh object.
class Connection {
public:
  Connection(Connection &&other) noexcept;
  Connection(const Connection &) = delete;
  Connection &operator=(const Connection &) = delete;
  ~Connection();

  // Sends heartbeats, runs jobs from Hutch and reports them. Returns after
  // printing why once the connection fails.
  void run(WorkerState &state);

private:
  explicit Connection(int fd) : fd(fd) {}
  friend std::optional<Connection> connect_to_hutch(const char *hutch_addr,
                                                    const char *token,
                                                    const WorkerState &state);

  // Returns the request ID, or nullopt if send failed.
  std::optional<std::uint32_t> send_frame(MessageType type,
                                          std::string_view payload = {});
  // The functions below return -1 when the connection is dead, or after the
  // workstation suspended, to register again.
  int send_reply(std::uint32_t request_id, const Reply &reply);
  int report_finish(std::uint64_t job_id, std::uint8_t exit_code);
  int send_output(const OutputChunk &chunk);
  int on_heartbeat_timer();
  int on_job_output(WorkerState &state);
  int on_job_exit(WorkerState &state);
  int read_frames(WorkerState &state);
  int handle_buffered(WorkerState &state);
  int handle_frame(const Frame &frame, WorkerState &state);
  int on_job_assign(const Frame &frame, WorkerState &state);
  int on_job_cancel(const Frame &frame, WorkerState &state);
  int on_suspend(const Frame &frame, const WorkerState &state);

  int fd;
  std::string buffer; // unparsed bytes, kept across recv calls
  std::uint32_t next_id = 1;
  std::optional<std::uint32_t> pending_heartbeat;
  // JobFinish request IDs awaiting a reply, mapped to their job IDs.
  std::map<std::uint32_t, std::uint64_t> pending_finishes;
  // JobOutput request IDs awaiting a reply. Hutch answers in order, so each
  // reply is for the front of unacked_output.
  std::set<std::uint32_t> pending_outputs;
};

// Connects, sends Hello with the token, then Register with the jobs in state.
// Returns nullopt after printing why if any step fails.
std::optional<Connection> connect_to_hutch(const char *hutch_addr,
                                           const char *token,
                                           const WorkerState &state);
