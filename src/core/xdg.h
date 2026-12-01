#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace xdg {

  [[nodiscard]] std::filesystem::path configHome();
  [[nodiscard]] std::filesystem::path dataHome();
  [[nodiscard]] std::vector<std::filesystem::path> configDirs();
  [[nodiscard]] std::vector<std::filesystem::path> dataDirs();

  // $XDG_DATA_HOME/icons, ~/.icons, then each $XDG_DATA_DIRS/icons.
  [[nodiscard]] std::vector<std::filesystem::path> iconBaseDirs();

  // Xcursor order: ~/.icons, $XDG_DATA_HOME/icons, each $XDG_DATA_DIRS/icons,
  // then /usr/share/pixmaps. XCURSOR_PATH overrides the list with ~ expansion.
  [[nodiscard]] std::vector<std::filesystem::path> cursorSearchDirs();

  [[nodiscard]] std::vector<std::string> currentDesktops();

} // namespace xdg
