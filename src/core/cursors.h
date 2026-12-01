#pragma once

#include "core/cursor_theme.h"
#include "core/external_edits.h"
#include "core/gsettings.h"
#include "core/settings_store.h"
#include "core/umbriel.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace cursors {

  struct Draft {
    std::string theme;
    int size = 24;
    std::string loadedTheme;
    int loadedSize = 24;
    bool resetTheme = false;
    bool resetAll = false;

    [[nodiscard]] bool dirty() const noexcept {
      return resetAll || resetTheme || theme != loadedTheme || size != loadedSize;
    }

    void setSize(int value);
    void resetThemeOnly();
    void resetAllValues();
    void discard();
    void markApplied();
  };

  struct Effective {
    std::string theme;
    int size = 24;
    std::string themeSource;
    std::string sizeSource;

    std::string liveTheme;
    std::string liveThemeSource;
    int liveSize = 24;
    std::string liveSizeSource;
    bool liveKnown = false;
    bool themeShadowed = false;
    bool sizeShadowed = false;
  };

  struct Target {
    std::string label;
    std::filesystem::path path;
    bool exists = false;
  };

  [[nodiscard]] Effective effective(
      const settings::Store& store, const umbriel::State& state, const settings::Store* saved = nullptr
  );
  [[nodiscard]] std::optional<std::string>
  validate(const Draft& draft, const std::vector<cursor_theme::Theme>& themes);

  [[nodiscard]] std::vector<Target> targets();
  [[nodiscard]] std::vector<settings::FileEdit> fileEdits(const Draft& draft);
  [[nodiscard]] std::vector<gsettings::Edit> gsettingsEdits(const Draft& draft);

  // Writes only changed managed keys under input.cursor.*.
  void applyToStore(settings::Store& store, const Draft& draft);

} // namespace cursors
