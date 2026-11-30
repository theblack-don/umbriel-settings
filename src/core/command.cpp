#include "core/command.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <string>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

  constexpr std::size_t kMaxCaptureBytes = 4U * 1024U * 1024U;

  void setNonBlocking(int fd) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
      (void)::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
  }

  void appendBounded(std::string& target, const char* data, std::size_t size, bool& truncated) {
    if (target.size() >= kMaxCaptureBytes) {
      truncated = true;
      return;
    }
    const std::size_t room = kMaxCaptureBytes - target.size();
    const std::size_t take = std::min(room, size);
    target.append(data, take);
    if (take < size) {
      truncated = true;
    }
  }

} // namespace

namespace command {

  Result run(const std::vector<std::string>& args, std::chrono::milliseconds timeout) {
    Result result;
    if (args.empty()) {
      return result;
    }

    int outPipe[2] = {-1, -1};
    int errPipe[2] = {-1, -1};
    if (::pipe(outPipe) != 0 || ::pipe(errPipe) != 0) {
      if (outPipe[0] >= 0) {
        ::close(outPipe[0]);
        ::close(outPipe[1]);
      }
      return result;
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
      ::close(outPipe[0]);
      ::close(outPipe[1]);
      ::close(errPipe[0]);
      ::close(errPipe[1]);
      return result;
    }

    if (pid == 0) {
      (void)::setpgid(0, 0);
      (void)::dup2(outPipe[1], STDOUT_FILENO);
      (void)::dup2(errPipe[1], STDERR_FILENO);

      const int devNull = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
      if (devNull >= 0) {
        (void)::dup2(devNull, STDIN_FILENO);
        if (devNull > STDERR_FILENO) {
          ::close(devNull);
        }
      }

      ::close(outPipe[0]);
      ::close(outPipe[1]);
      ::close(errPipe[0]);
      ::close(errPipe[1]);

      std::vector<char*> argv;
      argv.reserve(args.size() + 1);
      for (const std::string& arg : args) {
        argv.push_back(const_cast<char*>(arg.c_str()));
      }
      argv.push_back(nullptr);
      ::execvp(argv.front(), argv.data());
      _exit(127);
    }

    result.started = true;
    (void)::setpgid(pid, pid);
    ::close(outPipe[1]);
    ::close(errPipe[1]);
    setNonBlocking(outPipe[0]);
    setNonBlocking(errPipe[0]);

    const auto deadline = std::chrono::steady_clock::now() + timeout;
    bool outOpen = true;
    bool errOpen = true;
    bool reaped = false;
    int status = 0;

    while (!reaped || outOpen || errOpen) {
      if (!reaped) {
        const pid_t waitResult = ::waitpid(pid, &status, WNOHANG);
        if (waitResult == pid) {
          reaped = true;
          result.exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        } else if (waitResult < 0 && errno != EINTR) {
          reaped = true;
        }
      }

      const auto now = std::chrono::steady_clock::now();
      if (now >= deadline) {
        result.timedOut = true;
        (void)::kill(-pid, SIGKILL);
        (void)::kill(pid, SIGKILL);
        break;
      }

      pollfd fds[2] = {
          {.fd = outOpen ? outPipe[0] : -1, .events = POLLIN, .revents = 0},
          {.fd = errOpen ? errPipe[0] : -1, .events = POLLIN, .revents = 0},
      };
      const auto remaining =
          std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
      const int pollMs = static_cast<int>(std::clamp<long long>(remaining, 1, 100));
      const int pollResult = ::poll(fds, 2, pollMs);
      if (pollResult < 0) {
        if (errno == EINTR) {
          continue;
        }
        break;
      }

      char buffer[8192];
      if (outOpen && (fds[0].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) != 0) {
        for (;;) {
          const ssize_t n = ::read(outPipe[0], buffer, sizeof(buffer));
          if (n > 0) {
            appendBounded(result.out, buffer, static_cast<std::size_t>(n), result.truncated);
            continue;
          }
          if (n == 0) {
            outOpen = false;
            ::close(outPipe[0]);
          }
          if (n < 0 && errno == EINTR) {
            continue;
          }
          break;
        }
      }
      if (errOpen && (fds[1].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) != 0) {
        for (;;) {
          const ssize_t n = ::read(errPipe[0], buffer, sizeof(buffer));
          if (n > 0) {
            appendBounded(result.err, buffer, static_cast<std::size_t>(n), result.truncated);
            continue;
          }
          if (n == 0) {
            errOpen = false;
            ::close(errPipe[0]);
          }
          if (n < 0 && errno == EINTR) {
            continue;
          }
          break;
        }
      }
      if (!outOpen && !errOpen && !reaped) {
        // Drain the child's exit status without blocking forever.
        const auto reapDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
        while (std::chrono::steady_clock::now() < reapDeadline) {
          const pid_t waitResult = ::waitpid(pid, &status, WNOHANG);
          if (waitResult == pid) {
            reaped = true;
            result.exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
            break;
          }
          if (waitResult < 0 && errno != EINTR) {
            reaped = true;
            break;
          }
          ::usleep(2000);
        }
        if (!reaped) {
          result.timedOut = true;
          (void)::kill(-pid, SIGKILL);
          (void)::kill(pid, SIGKILL);
        }
      }
    }

    if (outOpen) {
      ::close(outPipe[0]);
    }
    if (errOpen) {
      ::close(errPipe[0]);
    }
    if (!reaped) {
      (void)::waitpid(pid, &status, 0);
      result.exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }

    return result;
  }

  bool exists(std::string_view name) {
    if (name.empty()) {
      return false;
    }
    if (name.find('/') != std::string_view::npos) {
      return ::access(std::string(name).c_str(), X_OK) == 0;
    }

    const char* pathEnv = std::getenv("PATH");
    if (pathEnv == nullptr) {
      return false;
    }
    std::string_view path(pathEnv);
    std::size_t start = 0;
    while (start <= path.size()) {
      const std::size_t end = path.find(':', start);
      const std::string_view part =
          path.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
      std::string candidate(part.empty() ? "." : std::string(part));
      candidate += '/';
      candidate += name;
      if (::access(candidate.c_str(), X_OK) == 0) {
        return true;
      }
      if (end == std::string_view::npos) {
        break;
      }
      start = end + 1;
    }
    return false;
  }

} // namespace command
