#include "runner.hpp"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <string>
// glibc 2.44's header lacks __BEGIN_DECLS, so C++ would mangle pidfd_open.
extern "C" {
#include <sys/pidfd.h>
}
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

// The shell's code for a command that could not run.
constexpr int cannot_run = 127;
// The code timeout(1) uses.
constexpr int timed_out_code = 124;
// Time a job gets to clean up between SIGTERM and SIGKILL.
constexpr std::chrono::seconds kill_grace{10};
// Holds output while the worker reconnects. Once it is full, the job blocks on
// its next write. The most an unprivileged user can ask for by default.
constexpr int pipe_size = 1 << 20;
constexpr std::size_t chunk_size = 64 * 1024;

std::optional<RunningJob> start_job(std::uint64_t id, const JobSpec &job,
                                    std::chrono::seconds timeout) {
  std::vector<char *> argv;
  for (const std::string &arg : job.args) {
    argv.push_back(const_cast<char *>(arg.c_str()));
  }
  argv.push_back(nullptr);
  int output[2];
  if (pipe2(output, O_CLOEXEC) < 0) {
    std::perror("pipe2");
    return std::nullopt;
  }
  if (fcntl(output[0], F_SETPIPE_SZ, pipe_size) < 0) {
    std::perror("fcntl(F_SETPIPE_SZ)");
  }
  pid_t pid = fork();
  if (pid < 0) {
    std::perror("fork");
    close(output[0]);
    close(output[1]);
    return std::nullopt;
  }
  // Both sides set the group, so stop_job works whichever runs first.
  if (pid == 0) {
    setpgid(0, 0);
    if (dup2(output[1], STDOUT_FILENO) < 0 ||
        dup2(output[1], STDERR_FILENO) < 0) {
      std::perror("dup2");
      _exit(cannot_run);
    }
    int null = open("/dev/null", O_RDONLY);
    if (null < 0 || dup2(null, STDIN_FILENO) < 0) {
      std::perror("/dev/null");
      _exit(cannot_run);
    }
    if (!job.cwd.empty() && chdir(job.cwd.c_str()) < 0) {
      std::perror(job.cwd.c_str());
      _exit(cannot_run);
    }
    execvp(argv[0], argv.data());
    std::perror(argv[0]);
    _exit(cannot_run);
  }
  close(output[1]);
  setpgid(pid, pid);
  // Nothing else reaps the child, so its pid can't be reused before this.
  int pidfd = pidfd_open(pid, 0);
  if (pidfd < 0) {
    std::perror("pidfd_open");
    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
    close(output[0]);
    return std::nullopt;
  }
  RunningJob running{id, pid, pidfd, output[0]};
  if (timeout.count() != 0) {
    running.deadline = std::chrono::steady_clock::now() + timeout;
  }
  return running;
}

bool exited(const RunningJob &job) {
  pollfd fd{job.pidfd, POLLIN, 0};
  return poll(&fd, 1, 0) != 0;
}

void stop_job(RunningJob &job) {
  // The job has not ended, so its group ID still belongs to it.
  if (kill(-job.pid, SIGTERM) < 0) {
    std::perror("kill");
  }
  // Hutch can ask again after a reconnect. That must not extend the grace.
  if (!job.stopping) {
    job.stopping = true;
    job.deadline = std::chrono::steady_clock::now() + kill_grace;
  }
}

void enforce_deadline(RunningJob &job) {
  if (!job.deadline || std::chrono::steady_clock::now() < *job.deadline) {
    return;
  }
  job.deadline.reset();
  if (job.stopping) {
    std::cout << "Killing job " << job.id << "\n";
    // The last process may have just exited.
    if (kill(-job.pid, SIGKILL) < 0 && errno != ESRCH) {
      std::perror("kill");
    }
    return;
  }
  // An exited job waits to be reaped while the worker reconnects. It didn't
  // time out.
  if (!exited(job)) {
    std::cout << "Job " << job.id << " reached its time limit\n";
    job.timed_out = true;
    stop_job(job);
  }
}

std::string read_output(RunningJob &job) {
  std::string bytes(chunk_size, '\0');
  ssize_t n = read(job.output, bytes.data(), bytes.size());
  if (n < 0) {
    std::perror("read(job output)");
  }
  if (n <= 0) {
    close(job.output);
    job.output = -1;
    return {};
  }
  bytes.resize(n);
  job.output_size += n;
  return bytes;
}

int output_waiting(const RunningJob &job) {
  int bytes = 0;
  if (job.output >= 0 && ioctl(job.output, FIONREAD, &bytes) < 0) {
    std::perror("ioctl(FIONREAD)");
  }
  return bytes;
}

std::uint8_t reap_job(RunningJob &job) {
  siginfo_t info{};
  int waited =
      waitid(static_cast<idtype_t>(P_PIDFD), job.pidfd, &info, WEXITED);
  close(job.pidfd);
  job.pidfd = -1;
  if (waited < 0) {
    // The pidfd was readable, so the job has exited. Report it as failed.
    std::perror("waitid");
    return 255;
  }
  if (job.timed_out) {
    return timed_out_code;
  }
  return info.si_code == CLD_EXITED ? info.si_status : 128 + info.si_status;
}

bool job_ended(RunningJob &job) {
  if (!job.exit_code) {
    if (!exited(job)) {
      return false;
    }
    job.exit_code = reap_job(job);
  }
  // enforce_deadline clears the deadline when it sends SIGKILL. Signal 0 only
  // checks whether the group still has processes.
  return !job.stopping || !job.deadline ||
         (kill(-job.pid, 0) < 0 && errno == ESRCH);
}
