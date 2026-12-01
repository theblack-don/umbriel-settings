#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cursor_theme {

  struct Theme {
    std::string id;
    std::string name;
    std::vector<std::filesystem::path> roots;
    std::vector<std::string> inherits;
  };

  struct Image {
    int width = 0;
    int height = 0;
    int hotspotX = 0;
    int hotspotY = 0;
    std::vector<std::uint8_t> rgba;
  };

  [[nodiscard]] std::vector<Theme> discover(const std::vector<std::filesystem::path>& baseDirs);
  [[nodiscard]] std::optional<std::filesystem::path>
  findCursor(const std::vector<Theme>& themes, std::string_view themeId, std::string_view name);

  // Parses one Xcursor image, choosing the image whose nominal size is nearest
  // to preferredSize. Animated cursors resolve to their first frame.
  [[nodiscard]] std::optional<Image> load(const std::filesystem::path& path, int preferredSize);

} // namespace cursor_theme
