#include "core/file_io.h"

#include "core/log.h"

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unistd.h>

namespace {

  constexpr Logger kLog("files");

  void setError(std::string* error, std::string message) {
    if (error != nullptr) {
      *error = std::move(message);
    }
  }

  std::string timestamp() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    std::tm local{};
    localtime_r(&seconds, &local);
    char buffer[32];
    std::strftime(buffer, sizeof(buffer), "%Y%m%d-%H%M%S", &local);
    return buffer;
  }

  std::string normalizedPath(const std::filesystem::path& path) {
    std::error_code ec;
    const std::filesystem::path absolute = std::filesystem::absolute(path, ec);
    return (ec ? path : absolute).lexically_normal().string();
  }

  std::string pathHash(std::string_view text) {
    std::uint32_t hash = 2166136261U;
    for (const unsigned char byte : text) {
      hash ^= byte;
      hash *= 16777619U;
    }
    return std::format("{:08x}", hash);
  }

  // Follow a symlink so replacing a managed path never replaces the link
  // itself. That is important for dotfile repositories and Nix profiles.
  std::filesystem::path writableTarget(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::is_symlink(path, ec) || ec) {
      return path;
    }
    const std::filesystem::path target = std::filesystem::weakly_canonical(path, ec);
    if (ec || target.empty()) {
      return path;
    }
    return target;
  }

} // namespace

namespace files {

  bool readText(const std::filesystem::path& path, std::string& out, std::string* error) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
      setError(error, "failed to open " + path.string());
      return false;
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    if (!input.good() && !input.eof()) {
      setError(error, "failed to read " + path.string());
      return false;
    }
    out = buffer.str();
    return true;
  }

  bool writeTextAtomic(const std::filesystem::path& path, std::string_view content, std::string* error) {
    const std::filesystem::path target = writableTarget(path);
    std::error_code ec;
    const std::filesystem::path parent = target.parent_path().empty() ? std::filesystem::path(".")
                                                                     : target.parent_path();
    std::filesystem::create_directories(parent, ec);
    if (ec) {
      setError(error, "failed to create " + parent.string() + ": " + ec.message());
      return false;
    }

    std::filesystem::perms mode = std::filesystem::perms::owner_read | std::filesystem::perms::owner_write
        | std::filesystem::perms::group_read | std::filesystem::perms::others_read;
    if (std::filesystem::is_regular_file(target, ec) && !ec) {
      const auto existing = std::filesystem::status(target, ec).permissions();
      if (!ec) {
        mode = existing;
      }
    }

    const std::filesystem::path temp =
        parent / ("." + target.filename().string() + ".tmp-" + std::to_string(::getpid()));

    const int fd = ::open(temp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
      setError(error, "failed to create " + temp.string() + ": " + std::strerror(errno));
      return false;
    }

    std::size_t written = 0;
    while (written < content.size()) {
      const ssize_t n = ::write(fd, content.data() + written, content.size() - written);
      if (n < 0) {
        if (errno == EINTR) {
          continue;
        }
        const std::string message = std::strerror(errno);
        (void)::close(fd);
        std::filesystem::remove(temp, ec);
        setError(error, "failed to write " + temp.string() + ": " + message);
        return false;
      }
      written += static_cast<std::size_t>(n);
    }
    if (::fsync(fd) != 0) {
      kLog.warn("fsync failed for {}: {}", temp.string(), std::strerror(errno));
    }
    if (::close(fd) != 0) {
      const std::string message = std::strerror(errno);
      std::filesystem::remove(temp, ec);
      setError(error, "failed to close " + temp.string() + ": " + message);
      return false;
    }

    std::error_code permissionError;
    std::filesystem::permissions(temp, mode, std::filesystem::perm_options::replace, permissionError);

    std::filesystem::rename(temp, target, ec);
    if (ec) {
      std::filesystem::remove(temp, ec);
      setError(error, "failed to replace " + target.string() + ": " + ec.message());
      return false;
    }
    return true;
  }

  std::filesystem::path stateDirectory() {
    if (const char* xdg = std::getenv("XDG_STATE_HOME"); xdg != nullptr && xdg[0] != '\0') {
      return std::filesystem::path(xdg) / "umbriel-settings";
    }
    if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
      return std::filesystem::path(home) / ".local" / "state" / "umbriel-settings";
    }
    return std::filesystem::path(".") / ".umbriel-settings-state";
  }

  std::filesystem::path backupDirectory() { return stateDirectory() / "backups"; }

  std::filesystem::path backupFile(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
      return {};
    }

    std::string content;
    if (!readText(path, content, nullptr)) {
      return {};
    }

    const std::filesystem::path directory = backupDirectory();
    std::filesystem::create_directories(directory, ec);
    if (ec) {
      kLog.warn("could not create backup directory {}: {}", directory.string(), ec.message());
      return {};
    }

    const std::filesystem::path backup = directory
        / (path.filename().string() + "." + timestamp() + "-" + pathHash(normalizedPath(path)) + ".bak");
    if (!writeTextAtomic(backup, content, nullptr)) {
      kLog.warn("could not back up {}", path.string());
      return {};
    }
    return backup;
  }

} // namespace files
