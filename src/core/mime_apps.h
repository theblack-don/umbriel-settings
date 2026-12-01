#pragma once

#include "core/desktop_entry.h"
#include "core/external_edits.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mime_apps {

  [[nodiscard]] std::filesystem::path writablePath();

  // Full read precedence chain, highest first.
  [[nodiscard]] std::vector<std::filesystem::path> precedenceFiles();

  // Existing desktop-specific <desktop>-mimeapps.list files that can shadow
  // the generic config-home file.
  [[nodiscard]] std::vector<std::filesystem::path> desktopSpecificFiles();

  [[nodiscard]] std::optional<std::string> explicitDefault(std::string_view mime);
  [[nodiscard]] std::optional<std::string>
  effectiveDefault(std::string_view mime, const desktop_entry::Catalog& catalog);
  [[nodiscard]] std::vector<std::string>
  associationsFor(std::string_view mime, const desktop_entry::Catalog& catalog);

  [[nodiscard]] settings::FileEdit fileEdits(std::string_view mime, std::optional<std::string> appId);

} // namespace mime_apps
