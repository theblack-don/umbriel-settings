#include "core/cursors.h"

#include "core/file_io.h"
#include "core/ini.h"
#include "core/xdg.h"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <string>
#include <string_view>
#include <system_error>

namespace {

  constexpr std::string_view kSchema = "org.gnome.desktop.interface";
  constexpr std::string_view kThemeKey = "cursor-theme";
  constexpr std::string_view kSizeKey = "cursor-size";

  std::string trim(std::string_view text) {
    const std::size_t begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string_view::npos) {
      return {};
    }
    const std::size_t end = text.find_last_not_of(" \t\r\n");
    return std::string(text.substr(begin, end - begin + 1));
  }

  std::optional<int> parseInt(std::string_view text) {
    const std::string value = trim(text);
    if (value.empty()) {
      return std::nullopt;
    }
    int result = 0;
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), result);
    if (error != std::errc{} || end != value.data() + value.size()) {
      return std::nullopt;
    }
    return result;
  }

  std::optional<std::string> iniValue(
      const std::filesystem::path& path, std::string_view section, std::string_view key
  ) {
    std::string text;
    if (!files::readText(path, text, nullptr)) {
      return std::nullopt;
    }
    return ini::get(text, section, key);
  }

  std::filesystem::path gtkPath(std::string_view version) {
    return xdg::configHome() / std::string(version) / "settings.ini";
  }

  bool fileExists(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec) && !ec;
  }

  bool knownTheme(const std::vector<cursor_theme::Theme>& themes, std::string_view id) {
    return std::ranges::any_of(themes, [id](const cursor_theme::Theme& theme) { return theme.id == id; });
  }

} // namespace

namespace cursors {

  void Draft::setSize(int value) {
    size = value;
    if (resetAll) {
      resetAll = false;
      resetTheme = true;
    }
  }

  void Draft::resetThemeOnly() {
    theme.clear();
    resetTheme = true;
    resetAll = false;
  }

  void Draft::resetAllValues() {
    theme.clear();
    size = 24;
    resetTheme = true;
    resetAll = true;
  }

  void Draft::discard() {
    theme = loadedTheme;
    size = loadedSize;
    resetTheme = false;
    resetAll = false;
  }

  void Draft::markApplied() {
    loadedTheme = theme;
    loadedSize = size;
    resetTheme = false;
    resetAll = false;
  }

  Effective effective(
      const settings::Store& store, const umbriel::State& state, const settings::Store* saved
  ) {
    Effective result;

    // Live values never consult the managed store: they describe what the
    // desktop is actually using right now.
    bool liveThemeFound = false;
    if (state.cursor.has_value() && !state.cursor->theme.empty()) {
      result.liveTheme = state.cursor->theme;
      result.liveThemeSource = "Umbriel";
      liveThemeFound = true;
    }
    if (!liveThemeFound) {
      if (const char* env = std::getenv("XCURSOR_THEME"); env != nullptr && env[0] != '\0') {
        result.liveTheme = env;
        result.liveThemeSource = "XCURSOR_THEME";
        liveThemeFound = true;
      }
    }
    if (!liveThemeFound) {
      const gsettings::StringResult value = gsettings::readString(kSchema, kThemeKey);
      if (value.ok && !value.value.empty()) {
        result.liveTheme = value.value;
        result.liveThemeSource = "GSettings";
        liveThemeFound = true;
      }
    }
    if (!liveThemeFound) {
      if (const auto value = iniValue(gtkPath("gtk-3.0"), "Settings", "gtk-cursor-theme-name");
          value.has_value() && !value->empty()) {
        result.liveTheme = *value;
        result.liveThemeSource = "GTK 3";
        liveThemeFound = true;
      }
    }
    if (!liveThemeFound) {
      if (const auto value = iniValue(gtkPath("gtk-4.0"), "Settings", "gtk-cursor-theme-name");
          value.has_value() && !value->empty()) {
        result.liveTheme = *value;
        result.liveThemeSource = "GTK 4";
        liveThemeFound = true;
      }
    }
    if (!liveThemeFound) {
      result.liveThemeSource = "System default";
    }

    bool liveSizeFound = false;
    if (state.cursor.has_value() && state.cursor->size > 0) {
      result.liveSize = state.cursor->size;
      result.liveSizeSource = "Umbriel";
      liveSizeFound = true;
    }
    if (!liveSizeFound) {
      if (const char* env = std::getenv("XCURSOR_SIZE"); env != nullptr && env[0] != '\0') {
        if (const auto value = parseInt(env); value.has_value() && *value > 0) {
          result.liveSize = *value;
          result.liveSizeSource = "XCURSOR_SIZE";
          liveSizeFound = true;
        }
      }
    }
    if (!liveSizeFound) {
      const gsettings::IntResult value = gsettings::readInt(kSchema, kSizeKey);
      if (value.ok && value.value > 0) {
        result.liveSize = value.value;
        result.liveSizeSource = "GSettings";
        liveSizeFound = true;
      }
    }
    if (!liveSizeFound) {
      if (const auto value = iniValue(gtkPath("gtk-3.0"), "Settings", "gtk-cursor-theme-size");
          value.has_value()) {
        if (const auto size = parseInt(*value); size.has_value() && *size > 0) {
          result.liveSize = *size;
          result.liveSizeSource = "GTK 3";
          liveSizeFound = true;
        }
      }
    }
    if (!liveSizeFound) {
      if (const auto value = iniValue(gtkPath("gtk-4.0"), "Settings", "gtk-cursor-theme-size");
          value.has_value()) {
        if (const auto size = parseInt(*value); size.has_value() && *size > 0) {
          result.liveSize = *size;
          result.liveSizeSource = "GTK 4";
          liveSizeFound = true;
        }
      }
    }
    if (!liveSizeFound) {
      result.liveSize = 24;
      result.liveSizeSource = "Default";
    }
    result.liveKnown = state.cursor.has_value();

    // The selected/staged baseline keeps the managed-store-first precedence so
    // syncCursorDraft remains stable.
    bool themeFound = false;
    if (const toml::node* node = store.get("input.cursor.theme"); node != nullptr) {
      if (const auto value = node->value<std::string>(); value.has_value() && !value->empty()) {
        result.theme = *value;
        result.themeSource = "Managed";
        themeFound = true;
      }
    }
    if (!themeFound) {
      result.theme = result.liveTheme;
      result.themeSource = result.liveThemeSource;
    }

    bool sizeFound = false;
    if (const toml::node* node = store.get("input.cursor.size"); node != nullptr) {
      if (const auto value = node->value<int>(); value.has_value() && *value > 0) {
        result.size = *value;
        result.sizeSource = "Managed";
        sizeFound = true;
      }
    }
    if (!sizeFound) {
      result.size = result.liveSize;
      result.sizeSource = result.liveSizeSource;
    }

    if (saved != nullptr && result.liveKnown) {
      if (const toml::node* node = saved->get("input.cursor.theme"); node != nullptr) {
        if (const auto value = node->value<std::string>(); value.has_value() && !value->empty()
            && *value != result.liveTheme) {
          result.themeShadowed = true;
        }
      }
      if (const toml::node* node = saved->get("input.cursor.size"); node != nullptr) {
        if (const auto value = node->value<int>(); value.has_value() && *value > 0
            && *value != result.liveSize) {
          result.sizeShadowed = true;
        }
      }
    }
    return result;
  }

  std::optional<std::string>
  validate(const Draft& draft, const std::vector<cursor_theme::Theme>& themes) {
    if (draft.size < 1 || draft.size > 512) {
      return "Cursor size must be between 1 and 512.";
    }
    if (draft.resetAll || draft.resetTheme || draft.theme.empty()) {
      return std::nullopt;
    }
    if (!knownTheme(themes, draft.theme)) {
      return "Cursor theme \"" + draft.theme + "\" is not installed.";
    }
    return std::nullopt;
  }

  std::vector<Target> targets() {
    return {
        Target{.label = "GTK 3", .path = gtkPath("gtk-3.0"), .exists = fileExists(gtkPath("gtk-3.0"))},
        Target{.label = "GTK 4", .path = gtkPath("gtk-4.0"), .exists = fileExists(gtkPath("gtk-4.0"))},
    };
  }

  std::vector<settings::FileEdit> fileEdits(const Draft& draft) {
    if (!draft.dirty()) {
      return {};
    }
    const std::optional<std::string> theme =
        draft.resetAll || draft.resetTheme || draft.theme.empty() ? std::nullopt
                                                                  : std::optional<std::string>(draft.theme);

    std::vector<settings::FileEdit> edits;
    for (const Target& target : targets()) {
      edits.push_back(settings::FileEdit{
          .path = target.path,
          .section = "Settings",
          .key = "gtk-cursor-theme-name",
          .value = theme,
      });
      edits.push_back(settings::FileEdit{
          .path = target.path,
          .section = "Settings",
          .key = "gtk-cursor-theme-size",
          .value = draft.resetAll ? std::nullopt : std::optional<std::string>(std::to_string(draft.size)),
      });
    }
    return edits;
  }

  std::vector<gsettings::Edit> gsettingsEdits(const Draft& draft) {
    if (!draft.dirty()) {
      return {};
    }
    if (draft.resetAll) {
      return {
          gsettings::Edit{.schema = std::string(kSchema), .key = std::string(kThemeKey), .value = std::nullopt},
          gsettings::Edit{
              .schema = std::string(kSchema),
              .key = std::string(kSizeKey),
              .value = std::nullopt,
              .isInt = true,
              .intValue = std::nullopt,
          },
      };
    }

    const std::optional<std::string> theme =
        draft.resetTheme || draft.theme.empty() ? std::nullopt : std::optional<std::string>(draft.theme);
    return {
        gsettings::Edit{.schema = std::string(kSchema), .key = std::string(kThemeKey), .value = theme},
        gsettings::Edit{
            .schema = std::string(kSchema),
            .key = std::string(kSizeKey),
            .value = std::nullopt,
            .isInt = true,
            .intValue = draft.size,
        },
    };
  }

  void applyToStore(settings::Store& store, const Draft& draft) {
    if (!draft.dirty()) {
      return;
    }
    if (draft.resetAll) {
      (void)store.remove("input.cursor.theme");
      (void)store.remove("input.cursor.size");
      return;
    }

    if (draft.resetTheme || draft.theme.empty()) {
      (void)store.remove("input.cursor.theme");
    } else if (draft.theme != draft.loadedTheme) {
      store.setString("input.cursor.theme", draft.theme);
    } else if (const toml::node* node = store.get("input.cursor.theme"); node != nullptr) {
      // Revert a previously staged value if the draft returned to the loaded theme.
      if (node->value<std::string>().value_or("") != draft.theme) {
        (void)store.remove("input.cursor.theme");
      }
    }

    if (draft.size != draft.loadedSize) {
      store.setInt("input.cursor.size", draft.size);
    } else if (const toml::node* node = store.get("input.cursor.size"); node != nullptr) {
      // Revert a previously staged value if the draft returned to the loaded size.
      if (node->value<int>().value_or(-1) != draft.size) {
        (void)store.remove("input.cursor.size");
      }
    }
  }

} // namespace cursors
