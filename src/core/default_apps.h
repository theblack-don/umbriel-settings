#pragma once

#include "core/desktop_entry.h"
#include "core/external_edits.h"

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace default_apps {

  struct Category {
    std::string id;
    std::string title;
    std::string glyph;
    std::vector<std::string> mimeTypes;
  };

  struct Draft {
    std::unordered_map<std::string, std::optional<std::string>> choices;
    std::unordered_map<std::string, std::optional<std::string>> loadedChoices;
    bool resetRequested = false;

    [[nodiscard]] bool dirty() const noexcept { return resetRequested || choices != loadedChoices; }
    void choose(std::string_view categoryId, std::optional<std::string> appId);
    void reset();
    void discard();
    void markApplied();
  };

  [[nodiscard]] const std::vector<Category>& categories();
  [[nodiscard]] Draft load();
  [[nodiscard]] std::size_t changedCategoryCount(const Draft& draft);
  [[nodiscard]] std::optional<std::string>
  validate(const Draft& draft, const desktop_entry::Catalog& catalog);

  [[nodiscard]] std::vector<std::string> candidates(
      const Category& category, const desktop_entry::Catalog& catalog,
      const std::vector<std::string>& associations
  );
  [[nodiscard]] std::optional<std::string>
  effectiveChoice(const Category& category, const desktop_entry::Catalog& catalog);

  [[nodiscard]] std::vector<settings::FileEdit>
  fileEdits(const Draft& draft, const desktop_entry::Catalog& catalog);

} // namespace default_apps
