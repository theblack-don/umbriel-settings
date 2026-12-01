#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace settings {

  struct FileEdit {
    std::filesystem::path path;
    std::string section;
    std::string key;
    std::optional<std::string> value;
  };

  struct FileEditResult {
    bool ok = false;
    std::string error;
    std::vector<std::filesystem::path> written;
  };

  // Groups edits by normalized path, preflights every target, then performs one
  // backup and one atomic write per changed file. Symlinks are followed only
  // when their target is a writable regular file outside the Nix store.
  [[nodiscard]] FileEditResult applyFileEdits(const std::vector<FileEdit>& edits);

} // namespace settings
