#include "core/external_edits.h"

#include "core/file_io.h"
#include "core/ini.h"
#include "core/log.h"

#include <cerrno>
#include <cstring>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>
#include <unistd.h>

namespace {

  constexpr Logger kLog("external-edits");

  struct Group {
    std::filesystem::path requested;
    std::filesystem::path target;
    std::vector<settings::FileEdit> edits;
    std::string text;
    bool changed = false;
  };

  std::string normalized(const std::filesystem::path& path) {
    std::error_code ec;
    const std::filesystem::path absolute = std::filesystem::absolute(path, ec);
    return (ec ? path : absolute).lexically_normal().string();
  }

  bool inNixStore(const std::filesystem::path& path) {
    const std::string text = path.lexically_normal().string();
    return text == "/nix/store" || text.starts_with("/nix/store/");
  }

  std::filesystem::path nearestExistingDirectory(std::filesystem::path path) {
    std::error_code ec;
    while (!path.empty() && !std::filesystem::exists(path, ec)) {
      const std::filesystem::path parent = path.parent_path();
      if (parent == path) {
        break;
      }
      path = parent;
    }
    return path.empty() ? std::filesystem::path(".") : path;
  }

  bool preflightWritable(const std::filesystem::path& target, std::string& error) {
    if (inNixStore(target)) {
      error = "refusing to write inside the Nix store: " + target.string();
      return false;
    }

    std::error_code ec;
    const std::filesystem::path parent = nearestExistingDirectory(target.parent_path());
    if (::access(parent.c_str(), W_OK | X_OK) != 0) {
      error = "directory is not writable: " + parent.string();
      return false;
    }

    if (std::filesystem::is_regular_file(target, ec) && !ec) {
      if (::access(target.c_str(), R_OK | W_OK) != 0) {
        error = "file is not writable: " + target.string();
        return false;
      }
    }
    return true;
  }

  bool resolveTarget(Group& group, std::string& error) {
    std::error_code ec;
    const std::filesystem::file_status linkStatus = std::filesystem::symlink_status(group.requested, ec);
    if (ec) {
      if (ec == std::errc::no_such_file_or_directory) {
        group.target = group.requested;
        return true;
      }
      error = "could not inspect " + group.requested.string() + ": " + ec.message();
      return false;
    }

    if (std::filesystem::is_symlink(linkStatus)) {
      const std::filesystem::path target = std::filesystem::weakly_canonical(group.requested, ec);
      if (ec || target.empty()) {
        error = "refusing to follow an unsafe symlink: " + group.requested.string();
        return false;
      }
      if (inNixStore(target)) {
        error = "refusing to modify the Nix store through " + group.requested.string();
        return false;
      }
      if (!std::filesystem::is_regular_file(target, ec) || ec) {
        error = "refusing to follow a symlink to a non-file: " + group.requested.string();
        return false;
      }
      group.target = target;
      return true;
    }

    if (std::filesystem::exists(linkStatus)) {
      if (!std::filesystem::is_regular_file(linkStatus)) {
        error = "refusing to edit a non-regular file: " + group.requested.string();
        return false;
      }
      group.target = group.requested;
      return true;
    }

    group.target = group.requested;
    return true;
  }

  bool readGroup(Group& group, std::string& error) {
    std::error_code ec;
    if (!std::filesystem::exists(group.target, ec)) {
      return true;
    }
    if (!files::readText(group.target, group.text, &error)) {
      error = "could not read " + group.target.string() + ": " + error;
      return false;
    }
    return true;
  }

} // namespace

namespace settings {

  FileEditResult applyFileEdits(const std::vector<FileEdit>& edits) {
    FileEditResult result;

    std::vector<Group> groups;
    std::unordered_map<std::string, std::size_t> byPath;
    for (const FileEdit& edit : edits) {
      const std::string key = normalized(edit.path);
      const auto found = byPath.find(key);
      if (found == byPath.end()) {
        byPath.emplace(key, groups.size());
        groups.push_back(Group{.requested = edit.path, .edits = {edit}});
      } else {
        groups[found->second].edits.push_back(edit);
      }
    }

    for (Group& group : groups) {
      std::string error;
      if (!resolveTarget(group, error)) {
        result.error = std::move(error);
        return result;
      }
      if (!readGroup(group, error)) {
        result.error = std::move(error);
        return result;
      }

      for (const FileEdit& edit : group.edits) {
        const bool changed = edit.value.has_value()
            ? ini::setKey(group.text, edit.section, edit.key, *edit.value)
            : ini::removeKey(group.text, edit.section, edit.key);
        group.changed = group.changed || changed;
      }

      if (!group.changed) {
        continue;
      }
      if (!preflightWritable(group.target, error)) {
        result.error = std::move(error);
        return result;
      }
    }

    for (Group& group : groups) {
      if (!group.changed) {
        continue;
      }
      const auto backup = files::backupFile(group.target);
      if (!backup.empty()) {
        kLog.info("backed up {} to {}", group.target.string(), backup.string());
      }
      std::string error;
      if (!files::writeTextAtomic(group.target, group.text, &error)) {
        result.error = "could not write " + group.target.string() + ": " + error;
        return result;
      }
      result.written.push_back(group.requested);
    }

    result.ok = true;
    return result;
  }

} // namespace settings
