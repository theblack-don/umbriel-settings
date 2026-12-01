#include "core/xdg.h"

#include <algorithm>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace {

  std::string envValue(std::string_view name) {
    const std::string key(name);
    const char* value = std::getenv(key.c_str());
    return value == nullptr ? std::string{} : std::string(value);
  }

  std::filesystem::path homeDir() {
    const std::string home = envValue("HOME");
    return home.empty() ? std::filesystem::path{} : std::filesystem::path(home);
  }

  std::string trim(std::string_view text) {
    const std::size_t begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string_view::npos) {
      return {};
    }
    const std::size_t end = text.find_last_not_of(" \t\r\n");
    return std::string(text.substr(begin, end - begin + 1));
  }

  std::vector<std::string> split(std::string_view text, std::string_view delimiters) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= text.size()) {
      const std::size_t end = text.find_first_of(delimiters, start);
      const std::string part = trim(text.substr(start, end == std::string_view::npos ? std::string_view::npos
                                                                                     : end - start));
      if (!part.empty()) {
        parts.push_back(part);
      }
      if (end == std::string_view::npos) {
        break;
      }
      start = end + 1;
    }
    return parts;
  }

  std::filesystem::path expandTilde(std::string_view value) {
    if (value == "~") {
      return homeDir();
    }
    if (value.starts_with("~/")) {
      return homeDir() / std::filesystem::path(std::string(value.substr(2)));
    }
    return std::filesystem::path(std::string(value));
  }

  void appendUnique(std::vector<std::filesystem::path>& paths, std::filesystem::path path) {
    if (path.empty()) {
      return;
    }
    const std::string normalized = path.lexically_normal().string();
    const auto exists = std::ranges::any_of(paths, [&normalized](const std::filesystem::path& existing) {
      return existing.lexically_normal().string() == normalized;
    });
    if (!exists) {
      paths.push_back(std::move(path));
    }
  }

  std::vector<std::filesystem::path> pathList(std::string_view value, std::string_view fallback) {
    const std::string source = value.empty() ? std::string(fallback) : std::string(value);
    std::vector<std::filesystem::path> paths;
    for (const std::string& part : split(source, ":")) {
      appendUnique(paths, std::filesystem::path(part));
    }
    return paths;
  }

} // namespace

namespace xdg {

  std::filesystem::path configHome() {
    const std::string configured = envValue("XDG_CONFIG_HOME");
    if (!configured.empty()) {
      return configured;
    }
    const std::filesystem::path home = homeDir();
    return home.empty() ? std::filesystem::path(".config") : home / ".config";
  }

  std::filesystem::path dataHome() {
    const std::string configured = envValue("XDG_DATA_HOME");
    if (!configured.empty()) {
      return configured;
    }
    const std::filesystem::path home = homeDir();
    return home.empty() ? std::filesystem::path(".local/share") : home / ".local/share";
  }

  std::vector<std::filesystem::path> configDirs() {
    return pathList(envValue("XDG_CONFIG_DIRS"), "/etc/xdg");
  }

  std::vector<std::filesystem::path> dataDirs() {
    return pathList(envValue("XDG_DATA_DIRS"), "/usr/local/share:/usr/share");
  }

  std::vector<std::filesystem::path> iconBaseDirs() {
    std::vector<std::filesystem::path> paths;
    appendUnique(paths, dataHome() / "icons");
    const std::filesystem::path home = homeDir();
    if (!home.empty()) {
      appendUnique(paths, home / ".icons");
    }
    for (const std::filesystem::path& directory : dataDirs()) {
      appendUnique(paths, directory / "icons");
    }
    return paths;
  }

  std::vector<std::filesystem::path> cursorSearchDirs() {
    const std::string configured = envValue("XCURSOR_PATH");
    if (!configured.empty()) {
      std::vector<std::filesystem::path> paths;
      for (const std::string& part : split(configured, ":")) {
        appendUnique(paths, expandTilde(part));
      }
      return paths;
    }

    std::vector<std::filesystem::path> paths;
    const std::filesystem::path home = homeDir();
    if (!home.empty()) {
      appendUnique(paths, home / ".icons");
    }
    appendUnique(paths, dataHome() / "icons");
    for (const std::filesystem::path& directory : dataDirs()) {
      appendUnique(paths, directory / "icons");
    }
    appendUnique(paths, "/usr/share/pixmaps");
    return paths;
  }

  std::vector<std::string> currentDesktops() {
    return split(envValue("XDG_CURRENT_DESKTOP"), ":;");
  }

} // namespace xdg
