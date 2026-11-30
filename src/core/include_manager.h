#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace config_edit {

  // Adds `fileName` to the [include.optional].files array in `text`, preserving
  // comments and unrelated content. `changed` is false when it was already
  // present. The resulting text is parsed again before returning success.
  [[nodiscard]] bool ensureOptionalIncludeText(
      std::string& text, std::string_view fileName, bool& changed, std::string& error
  );

  // Reads `configPath`, edits it, and writes it atomically with a backup in the
  // state directory. Returns false on I/O or TOML errors.
  [[nodiscard]] bool ensureOptionalInclude(
      const std::filesystem::path& configPath, std::string_view fileName, bool& changed, std::string& error
  );

} // namespace config_edit
