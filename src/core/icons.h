#pragma once

#include "core/external_edits.h"
#include "core/gsettings.h"
#include "core/icon_theme.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace icons {

  struct Draft {
    std::string theme;
    std::string loadedTheme;
    bool resetRequested = false;

    [[nodiscard]] bool dirty() const noexcept { return resetRequested || theme != loadedTheme; }
    void reset();
    void discard();
    void markApplied();
  };

  struct EffectiveTheme {
    std::string theme;
    std::string source;
  };

  struct Target {
    std::string label;
    std::filesystem::path path;
    std::string section;
    std::string key;
    bool exists = false;
  };

  [[nodiscard]] EffectiveTheme effectiveTheme(const std::vector<icon_theme::Theme>& catalog);
  [[nodiscard]] std::optional<std::string>
  validate(const Draft& draft, const std::vector<icon_theme::Theme>& catalog);

  [[nodiscard]] std::vector<settings::FileEdit> fileEdits(const Draft& draft);
  [[nodiscard]] std::vector<gsettings::Edit> gsettingsEdits(const Draft& draft);
  [[nodiscard]] std::vector<Target> targets();

} // namespace icons
