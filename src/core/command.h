#pragma once

#include <chrono>
#include <string>
#include <string_view>
#include <vector>

namespace command {

  struct Result {
    int exitCode = -1;
    std::string out;
    std::string err;
    bool started = false;
    bool timedOut = false;
    bool truncated = false;

    [[nodiscard]] bool ok() const noexcept { return started && !timedOut && exitCode == 0; }
  };

  // Runs an executable directly (no shell). Captures stdout and stderr, with a
  // bounded output size and an optional timeout that kills the child's process
  // group. Safe to call from the UI thread for short-lived helper commands.
  [[nodiscard]] Result run(const std::vector<std::string>& args, std::chrono::milliseconds timeout);

  inline Result run(const std::vector<std::string>& args) {
    return run(args, std::chrono::milliseconds(5000));
  }

  [[nodiscard]] bool exists(std::string_view name);

} // namespace command
