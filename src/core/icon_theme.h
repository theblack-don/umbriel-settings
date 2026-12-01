#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace icon_theme {

  struct Theme {
    std::string id;
    std::string name;
    std::string comment;
    std::string example;
    bool hidden = false;
    std::vector<std::filesystem::path> roots;
    std::vector<std::string> directories;
    std::vector<std::string> scaledDirectories;
    std::vector<std::string> inherits;
  };

  // Discovers themes from each base directory's <theme>/index.theme. Duplicate
  // IDs are merged in base-directory order; hidden themes are still returned.
  [[nodiscard]] std::vector<Theme> discover(const std::vector<std::filesystem::path>& baseDirs);

  // Exact size, then closest size, then scalable directories, then Inherits
  // recursion, then hicolor, then the sibling pixmaps directories.
  [[nodiscard]] std::optional<std::filesystem::path> findIcon(
      const std::vector<Theme>& themes, std::string_view themeId, std::string_view name, int size, int scale = 1
  );

  // Searches only this theme's roots; no Inherits or hicolor fallback.
  [[nodiscard]] std::optional<std::filesystem::path>
  findIconInTheme(const Theme& theme, std::string_view name, int size, int scale = 1);

} // namespace icon_theme
