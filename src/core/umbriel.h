#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace umbriel {

  struct Colors {
    std::string background;
    std::string textPrimary;
    std::string textMuted;
    std::string accentPrimary;
    std::string accentSecondary;
    std::string warning;
    std::string error;
    std::string borderFocused;
    std::string borderUnfocused;
    std::string backdrop;
  };

  struct OutputMode {
    int width = 0;
    int height = 0;
    int refreshMhz = 0;
    bool current = false;
    bool preferred = false;
  };

  struct Output {
    std::string name;
    std::string description;
    std::string mode;
    int width = 0;
    int height = 0;
    int x = 0;
    int y = 0;
    double scale = 1.0;
    std::string transform = "normal";
    bool enabled = true;
    std::vector<OutputMode> modes;
  };

  struct Cursor {
    std::string theme;
    int size = 24;
  };

  struct General {
    std::optional<std::string> modKey;
    bool xwayland = true;
    bool xwaylandNativeResolution = false;
    bool xwaylandXsettings = true;
    bool nvidiaSyncWorkaround = true;
    bool showCheatsheet = true;
    bool focusOnActivate = false;
    bool attachModalDialogs = true;
    bool honorRestoredMaximize = false;
    std::string xwaylandPrimaryOutput;
    std::vector<std::string> autostart;
  };

  struct State {
    bool umbrielFound = false;
    bool compositorRunning = false;
    std::string version;
    std::filesystem::path configPath;
    std::filesystem::path managedPath;
    bool managedExists = false;
    bool includePresent = false;
    std::vector<Output> outputs;
    std::optional<Colors> colors;
    std::optional<General> general;
    std::optional<Cursor> cursor;
  };

  [[nodiscard]] std::filesystem::path configDirectory();
  [[nodiscard]] std::filesystem::path defaultConfigPath();
  [[nodiscard]] std::filesystem::path managedConfigPath();
  [[nodiscard]] constexpr std::string_view managedFileName() { return "umbriel-settings.toml"; }

  [[nodiscard]] State query(const std::filesystem::path& configPath);
  [[nodiscard]] bool includePresent(const std::filesystem::path& configPath, std::string_view fileName);
  [[nodiscard]] std::string formatOutputMode(int width, int height, int refreshMhz);

} // namespace umbriel
