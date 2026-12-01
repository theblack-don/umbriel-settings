#include "core/icons.h"

#include "core/file_io.h"
#include "core/ini.h"
#include "core/xdg.h"

#include <algorithm>
#include <cstdlib>
#include <string>
#include <string_view>
#include <system_error>

namespace {

  constexpr std::string_view kGSettingsSchema = "org.gnome.desktop.interface";
  constexpr std::string_view kGSettingsKey = "icon-theme";

  std::string lower(std::string_view text) {
    std::string value(text);
    for (char& c : value) {
      if (c >= 'A' && c <= 'Z') {
        c = static_cast<char>(c + ('a' - 'A'));
      }
    }
    return value;
  }

  bool fileExists(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec) && !ec;
  }

  std::optional<std::string> iniValue(const std::filesystem::path& path, std::string_view section,
      std::string_view key) {
    std::string text;
    if (!files::readText(path, text, nullptr)) {
      return std::nullopt;
    }
    return ini::get(text, section, key);
  }

  bool knownTheme(const std::vector<icon_theme::Theme>& catalog, std::string_view id) {
    return std::ranges::any_of(catalog, [id](const icon_theme::Theme& theme) { return theme.id == id; });
  }

  std::filesystem::path gtkPath(std::string_view version) {
    return xdg::configHome() / std::string(version) / "settings.ini";
  }

  std::filesystem::path qtPath(std::string_view version) {
    return xdg::configHome() / std::string(version) / (std::string(version) + ".conf");
  }

  std::filesystem::path kdePath() { return xdg::configHome() / "kdeglobals"; }

  std::string qtPlatform() {
    const char* value = std::getenv("QT_QPA_PLATFORMTHEME");
    return value == nullptr ? std::string{} : lower(value);
  }

  bool qt5Detected() {
    const std::string platform = qtPlatform();
    return platform.find("qt5ct") != std::string::npos || platform == "qtct";
  }

  bool qt6Detected() {
    const std::string platform = qtPlatform();
    return platform.find("qt6ct") != std::string::npos || platform == "qtct";
  }

} // namespace

namespace icons {

  void Draft::reset() {
    theme.clear();
    resetRequested = true;
  }

  void Draft::discard() {
    theme = loadedTheme;
    resetRequested = false;
  }

  void Draft::markApplied() {
    loadedTheme = theme;
    resetRequested = false;
  }

  EffectiveTheme effectiveTheme(const std::vector<icon_theme::Theme>& catalog) {
    const gsettings::StringResult gsettingsValue = gsettings::readString(kGSettingsSchema, kGSettingsKey);
    if (gsettingsValue.ok && !gsettingsValue.value.empty() && knownTheme(catalog, gsettingsValue.value)) {
      return {.theme = gsettingsValue.value, .source = "GSettings"};
    }

    const std::filesystem::path gtk3 = gtkPath("gtk-3.0");
    if (const auto value = iniValue(gtk3, "Settings", "gtk-icon-theme-name");
        value.has_value() && !value->empty() && knownTheme(catalog, *value)) {
      return {.theme = *value, .source = "GTK 3"};
    }

    const std::filesystem::path gtk4 = gtkPath("gtk-4.0");
    if (const auto value = iniValue(gtk4, "Settings", "gtk-icon-theme-name");
        value.has_value() && !value->empty() && knownTheme(catalog, *value)) {
      return {.theme = *value, .source = "GTK 4"};
    }

    return {.theme = {}, .source = "Not detected"};
  }

  std::optional<std::string> validate(const Draft& draft, const std::vector<icon_theme::Theme>& catalog) {
    if (draft.resetRequested || draft.theme.empty()) {
      return std::nullopt;
    }
    if (!knownTheme(catalog, draft.theme)) {
      return "Icon theme \"" + draft.theme + "\" is not installed.";
    }
    return std::nullopt;
  }

  std::vector<Target> targets() {
    std::vector<Target> result;
    result.push_back(Target{
        .label = "GTK 3",
        .path = gtkPath("gtk-3.0"),
        .section = "Settings",
        .key = "gtk-icon-theme-name",
        .exists = fileExists(gtkPath("gtk-3.0")),
    });
    result.push_back(Target{
        .label = "GTK 4",
        .path = gtkPath("gtk-4.0"),
        .section = "Settings",
        .key = "gtk-icon-theme-name",
        .exists = fileExists(gtkPath("gtk-4.0")),
    });

    if (fileExists(qtPath("qt5ct")) || qt5Detected()) {
      result.push_back(Target{
          .label = "Qt 5ct",
          .path = qtPath("qt5ct"),
          .section = "Appearance",
          .key = "icon_theme",
          .exists = fileExists(qtPath("qt5ct")),
      });
    }
    if (fileExists(qtPath("qt6ct")) || qt6Detected()) {
      result.push_back(Target{
          .label = "Qt 6ct",
          .path = qtPath("qt6ct"),
          .section = "Appearance",
          .key = "icon_theme",
          .exists = fileExists(qtPath("qt6ct")),
      });
    }
    if (fileExists(kdePath())) {
      result.push_back(Target{
          .label = "KDE",
          .path = kdePath(),
          .section = "Icons",
          .key = "Theme",
          .exists = true,
      });
    }
    return result;
  }

  std::vector<settings::FileEdit> fileEdits(const Draft& draft) {
    if (!draft.dirty()) {
      return {};
    }
    const std::optional<std::string> value =
        draft.resetRequested || draft.theme.empty() ? std::nullopt : std::optional<std::string>(draft.theme);

    std::vector<settings::FileEdit> edits;
    for (const Target& target : targets()) {
      edits.push_back(settings::FileEdit{
          .path = target.path,
          .section = target.section,
          .key = target.key,
          .value = value,
      });
    }
    return edits;
  }

  std::vector<gsettings::Edit> gsettingsEdits(const Draft& draft) {
    if (!draft.dirty()) {
      return {};
    }
    return {gsettings::Edit{
        .schema = std::string(kGSettingsSchema),
        .key = std::string(kGSettingsKey),
        .value = draft.resetRequested || draft.theme.empty() ? std::nullopt
                                                             : std::optional<std::string>(draft.theme),
    }};
  }

} // namespace icons
