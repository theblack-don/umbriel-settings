#pragma once

#include <filesystem>
#include <string>

namespace settings {

  struct ApplyResult {
    bool ok = false;
    std::string error;
    bool includeChanged = false;
  };

  // Validates `content` as the candidate managed settings file before touching
  // the live configuration. On success the managed file is saved, the optional
  // include is added if necessary, and Umbriel is asked to reload.
  [[nodiscard]] ApplyResult applyManagedSettings(
      const std::filesystem::path& configPath, const std::filesystem::path& managedPath, const std::string& content,
      bool reload = true
  );

} // namespace settings
