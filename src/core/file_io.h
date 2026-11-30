#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace files {

  [[nodiscard]] bool readText(const std::filesystem::path& path, std::string& out, std::string* error = nullptr);
  [[nodiscard]] bool writeTextAtomic(
      const std::filesystem::path& path, std::string_view content, std::string* error = nullptr
  );

  [[nodiscard]] std::filesystem::path stateDirectory();
  [[nodiscard]] std::filesystem::path backupDirectory();
  // Copies an existing file into the state backup directory. Returns the
  // backup path, or an empty path when the source does not exist. Best effort:
  // an unwritable backup directory must not block a settings write.
  [[nodiscard]] std::filesystem::path backupFile(const std::filesystem::path& path);

} // namespace files
