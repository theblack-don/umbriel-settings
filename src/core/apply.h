#pragma once

#include <filesystem>
#include <string>

namespace settings {

  struct ApplyResult {
    bool ok = false;
    std::string error;
    bool includeChanged = false;
    bool managedWritten = false;
    bool reloadFailed = false;
  };

  // Validates `content` against a temporary candidate and wrapper. Live config
  // and managed files are never touched.
  [[nodiscard]] ApplyResult validateManagedSettings(
      const std::filesystem::path& configPath, const std::filesystem::path& managedPath, const std::string& content
  );

  // Publishes already-validated content: backups, managed file, optional
  // include, and an optional Umbriel reload.
  [[nodiscard]] ApplyResult publishManagedSettings(
      const std::filesystem::path& configPath, const std::filesystem::path& managedPath, const std::string& content,
      bool reload = true
  );

  // Convenience wrapper: validate first, then publish.
  [[nodiscard]] ApplyResult applyManagedSettings(
      const std::filesystem::path& configPath, const std::filesystem::path& managedPath, const std::string& content,
      bool reload = true
  );

} // namespace settings
