#include "runner.hpp"

#include <csignal>
#include <cstdio>
#include <fcntl.h>
#include <string>
// glibc 2.44's header lacks __BEGIN_DECLS, so C++ would mangle pidfd_open.
extern "C" {
#include <sys/pidfd.h>
}
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

// The shell's code for a command that could not run.
constexpr int cannot_run = 127;

std::optional<RunningJob> start_job(std::uint64_t id, const JobSpec &job) {
  std::vector<char *> argv;
  for (const std::string &arg : job.args) {
    argv.push_back(const_cast<char *>(arg.c_str()));
  }
  argv.push_back(nullptr);
  pid_t pid = fork();
  if (pid < 0) {
    std::perror("fork");
    return std::nullopt;
  }
  // Both sides set the group, so stop_job works whichever runs first.
  if (pid == 0) {
    setpgid(0, 0);
    // The job's output goes to the worker's journal until it is streamed.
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
  setpgid(pid, pid);
  // Nothing else reaps the child, so its pid can't be reused before this.
  int pidfd = pidfd_open(pid, 0);
  if (pidfd < 0) {
    std::perror("pidfd_open");
    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
    return std::nullopt;
  }
  return RunningJob{id, pid, pidfd};
}

void stop_job(const RunningJob &job) {
  // The job is not reaped yet, so its group ID still belongs to it.
  if (kill(-job.pid, SIGTERM) < 0) {
    std::perror("kill");
  }
}

std::uint8_t reap_job(const RunningJob &job) {
  siginfo_t info{};
  int waited =
      waitid(static_cast<idtype_t>(P_PIDFD), job.pidfd, &info, WEXITED);
  close(job.pidfd);
  if (waited < 0) {
    // The pidfd was readable, so the job has exited. Report it as failed.
    std::perror("waitid");
    return 255;
  }
  return info.si_code == CLD_EXITED ? info.si_status : 128 + info.si_status;
}
