#include "core/mime_apps.h"

#include "core/file_io.h"
#include "core/ini.h"
#include "core/xdg.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

  constexpr std::string_view kDefaults = "Default Applications";
  constexpr std::string_view kAdded = "Added Associations";
  constexpr std::string_view kRemoved = "Removed Associations";

  struct Lists {
    std::unordered_map<std::string, std::vector<std::string>> defaults;
    std::unordered_map<std::string, std::vector<std::string>> added;
    std::unordered_map<std::string, std::vector<std::string>> removed;
  };

  std::string trim(std::string_view text) {
    const std::size_t begin = text.find_first_not_of(" \t\r");
    if (begin == std::string_view::npos) {
      return {};
    }
    const std::size_t end = text.find_last_not_of(" \t\r");
    return std::string(text.substr(begin, end - begin + 1));
  }

  std::string lower(std::string_view text) {
    std::string value(text);
    for (char& c : value) {
      if (c >= 'A' && c <= 'Z') {
        c = static_cast<char>(c + ('a' - 'A'));
      }
    }
    return value;
  }

  std::vector<std::string> splitList(std::string_view text) {
    std::vector<std::string> values;
    std::size_t start = 0;
    while (start <= text.size()) {
      const std::size_t semicolon = text.find(';', start);
      std::string value =
          trim(text.substr(start, semicolon == std::string_view::npos ? std::string_view::npos
                                                                      : semicolon - start));
      if (!value.empty()) {
        values.push_back(std::move(value));
      }
      if (semicolon == std::string_view::npos) {
        break;
      }
      start = semicolon + 1;
    }
    return values;
  }

  bool readIfExists(const std::filesystem::path& path, std::string& text) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
      return false;
    }
    return files::readText(path, text, nullptr);
  }

  void addList(std::unordered_map<std::string, std::vector<std::string>>& target, std::string_view text,
               std::string_view section) {
    for (const std::string& key : ini::keys(text, section)) {
      const std::optional<std::string> value = ini::get(text, section, key);
      if (value.has_value()) {
        target[key] = splitList(*value);
      }
    }
  }

  Lists parseLists(std::string_view text) {
    Lists lists;
    addList(lists.defaults, text, kDefaults);
    addList(lists.added, text, kAdded);
    addList(lists.removed, text, kRemoved);
    return lists;
  }

  void appendUnique(std::vector<std::string>& values, const std::vector<std::string>& additions) {
    for (const std::string& value : additions) {
      if (std::ranges::find(values, value) == values.end()) {
        values.push_back(value);
      }
    }
  }

  void appendPath(std::vector<std::filesystem::path>& paths, std::filesystem::path path) {
    const std::string normalized = path.lexically_normal().string();
    for (const std::filesystem::path& existing : paths) {
      if (existing.lexically_normal().string() == normalized) {
        return;
      }
    }
    paths.push_back(std::move(path));
  }

  std::vector<std::string> desktopNames() {
    std::vector<std::string> names;
    for (const std::string& desktop : xdg::currentDesktops()) {
      const std::string name = lower(desktop);
      if (!name.empty() && std::ranges::find(names, name) == names.end()) {
        names.push_back(name);
      }
    }
    return names;
  }

  std::vector<std::filesystem::path> desktopSpecificPaths() {
    std::vector<std::filesystem::path> paths;
    const std::vector<std::string> desktops = desktopNames();
    for (const std::string& desktop : desktops) {
      appendPath(paths, xdg::configHome() / (desktop + "-mimeapps.list"));
    }
    for (const std::filesystem::path& directory : xdg::configDirs()) {
      for (const std::string& desktop : desktops) {
        appendPath(paths, directory / (desktop + "-mimeapps.list"));
      }
    }
    return paths;
  }

} // namespace

namespace mime_apps {

  std::filesystem::path writablePath() { return xdg::configHome() / "mimeapps.list"; }

  std::vector<std::filesystem::path> precedenceFiles() {
    std::vector<std::filesystem::path> files;
    const std::filesystem::path config = xdg::configHome();
    const std::vector<std::string> desktops = desktopNames();
    for (const std::string& desktop : desktops) {
      appendPath(files, config / (desktop + "-mimeapps.list"));
    }
    appendPath(files, config / "mimeapps.list");

    for (const std::filesystem::path& directory : xdg::configDirs()) {
      for (const std::string& desktop : desktops) {
        appendPath(files, directory / (desktop + "-mimeapps.list"));
      }
      appendPath(files, directory / "mimeapps.list");
    }

    appendPath(files, xdg::dataHome() / "applications" / "mimeapps.list");
    for (const std::filesystem::path& directory : xdg::dataDirs()) {
      appendPath(files, directory / "applications" / "mimeapps.list");
    }
    return files;
  }

  std::vector<std::filesystem::path> desktopSpecificFiles() {
    std::vector<std::filesystem::path> existing;
    for (const std::filesystem::path& path : desktopSpecificPaths()) {
      std::error_code ec;
      if (std::filesystem::is_regular_file(path, ec) && !ec) {
        existing.push_back(path);
      }
    }
    return existing;
  }

  std::optional<std::string> explicitDefault(std::string_view mime) {
    std::string text;
    if (!readIfExists(writablePath(), text)) {
      return std::nullopt;
    }
    const std::optional<std::string> value = ini::get(text, kDefaults, mime);
    if (!value.has_value()) {
      return std::nullopt;
    }
    const std::vector<std::string> values = splitList(*value);
    return values.empty() ? std::nullopt : std::optional<std::string>(values.front());
  }

  std::optional<std::string>
  effectiveDefault(std::string_view mime, const desktop_entry::Catalog& catalog) {
    for (const std::filesystem::path& path : precedenceFiles()) {
      std::string text;
      if (!readIfExists(path, text)) {
        continue;
      }
      const Lists lists = parseLists(text);
      const auto found = lists.defaults.find(std::string(mime));
      if (found == lists.defaults.end()) {
        continue;
      }
      for (const std::string& id : found->second) {
        if (catalog.byId.contains(id)) {
          return id;
        }
      }
    }

    for (const std::string& id : associationsFor(mime, catalog)) {
      if (catalog.byId.contains(id)) {
        return id;
      }
    }
    return std::nullopt;
  }

  std::vector<std::string>
  associationsFor(std::string_view mime, const desktop_entry::Catalog& catalog) {
    std::vector<std::string> added;
    std::unordered_set<std::string> removed;

    for (const std::filesystem::path& path : precedenceFiles()) {
      std::string text;
      if (!readIfExists(path, text)) {
        continue;
      }
      const Lists lists = parseLists(text);
      if (const auto found = lists.added.find(std::string(mime)); found != lists.added.end()) {
        appendUnique(added, found->second);
      }
      if (const auto found = lists.removed.find(std::string(mime)); found != lists.removed.end()) {
        for (const std::string& id : found->second) {
          removed.insert(id);
        }
      }
    }

    std::vector<std::string> result;
    for (const std::string& id : added) {
      if (!removed.contains(id)) {
        appendUnique(result, {id});
      }
    }
    for (const desktop_entry::App& app : catalog.apps) {
      if (removed.contains(app.id) || std::ranges::find(result, app.id) != result.end()) {
        continue;
      }
      if (std::ranges::find(app.mimeTypes, mime) != app.mimeTypes.end()) {
        result.push_back(app.id);
      }
    }
    return result;
  }

  settings::FileEdit fileEdits(std::string_view mime, std::optional<std::string> appId) {
    return settings::FileEdit{
        .path = writablePath(),
        .section = std::string(kDefaults),
        .key = std::string(mime),
        .value = appId.has_value() && !appId->empty() ? appId : std::nullopt,
    };
  }

} // namespace mime_apps
