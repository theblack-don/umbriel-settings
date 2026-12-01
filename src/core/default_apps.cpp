#include "core/default_apps.h"

#include "core/mime_apps.h"

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

  std::string lower(std::string_view text) {
    std::string value(text);
    for (char& c : value) {
      if (c >= 'A' && c <= 'Z') {
        c = static_cast<char>(c + ('a' - 'A'));
      }
    }
    return value;
  }

  std::optional<std::string> choiceFor(
      const std::unordered_map<std::string, std::optional<std::string>>& choices, std::string_view category
  ) {
    const auto found = choices.find(std::string(category));
    return found == choices.end() ? std::nullopt : found->second;
  }

  std::optional<std::string> primaryMime(const default_apps::Category& category) {
    return category.mimeTypes.empty() ? std::nullopt : std::optional<std::string>(category.mimeTypes.front());
  }

} // namespace

namespace default_apps {

  void Draft::choose(std::string_view categoryId, std::optional<std::string> appId) {
    choices[std::string(categoryId)] = std::move(appId);
    resetRequested = false;
  }

  void Draft::reset() {
    choices.clear();
    for (const Category& category : categories()) {
      choices.emplace(category.id, std::nullopt);
    }
    resetRequested = true;
  }

  void Draft::discard() {
    choices = loadedChoices;
    resetRequested = false;
  }

  void Draft::markApplied() {
    loadedChoices = choices;
    resetRequested = false;
  }

  const std::vector<Category>& categories() {
    static const std::vector<Category> kCategories{
        Category{
            .id = "browser",
            .title = "Browser",
            .glyph = "world",
            .mimeTypes = {
                "x-scheme-handler/https",
                "x-scheme-handler/http",
                "text/html",
                "application/xhtml+xml",
            },
        },
        Category{
            .id = "mail",
            .title = "Mail",
            .glyph = "mail",
            .mimeTypes = {"x-scheme-handler/mailto", "message/rfc822"},
        },
        Category{
            .id = "files",
            .title = "Files",
            .glyph = "folder",
            .mimeTypes = {"inode/directory"},
        },
        Category{
            .id = "editor",
            .title = "Editor",
            .glyph = "file-text",
            .mimeTypes = {"text/plain"},
        },
        Category{
            .id = "images",
            .title = "Images",
            .glyph = "photo",
            .mimeTypes = {
                "image/png",
                "image/jpeg",
                "image/gif",
                "image/webp",
                "image/avif",
                "image/heic",
                "image/bmp",
                "image/tiff",
            },
        },
        Category{
            .id = "video",
            .title = "Video",
            .glyph = "movie",
            .mimeTypes = {"video/mp4", "video/x-matroska", "video/webm", "video/ogg"},
        },
        Category{
            .id = "audio",
            .title = "Audio",
            .glyph = "music",
            .mimeTypes = {"audio/mpeg", "audio/ogg", "audio/flac", "audio/x-flac", "audio/wav"},
        },
        Category{
            .id = "pdf",
            .title = "PDF",
            .glyph = "file-type-pdf",
            .mimeTypes = {"application/pdf"},
        },
        Category{
            .id = "archives",
            .title = "Archives",
            .glyph = "archive",
            .mimeTypes = {
                "application/zip",
                "application/x-7z-compressed",
                "application/x-tar",
                "application/gzip",
                "application/x-rar-compressed",
            },
        },
    };
    return kCategories;
  }

  Draft load() {
    Draft draft;
    for (const Category& category : categories()) {
      std::optional<std::string> choice;
      if (const std::optional<std::string> primary = primaryMime(category); primary.has_value()) {
        choice = mime_apps::explicitDefault(*primary);
      }
      draft.choices.emplace(category.id, choice);
      draft.loadedChoices.emplace(category.id, std::move(choice));
    }
    return draft;
  }

  std::size_t changedCategoryCount(const Draft& draft) {
    std::size_t count = 0;
    for (const Category& category : categories()) {
      if (draft.resetRequested || choiceFor(draft.choices, category.id) != choiceFor(draft.loadedChoices, category.id)) {
        ++count;
      }
    }
    return count;
  }

  std::optional<std::string>
  validate(const Draft& draft, const desktop_entry::Catalog& catalog) {
    if (draft.resetRequested) {
      return std::nullopt;
    }
    for (const Category& category : categories()) {
      const std::optional<std::string> choice = choiceFor(draft.choices, category.id);
      if (choice == choiceFor(draft.loadedChoices, category.id)) {
        continue;
      }
      if (choice.has_value() && !catalog.byId.contains(*choice)) {
        return "The selected application for " + category.title + " is not installed: " + *choice;
      }
    }
    return std::nullopt;
  }

  std::vector<std::string> candidates(
      const Category& category, const desktop_entry::Catalog& catalog,
      const std::vector<std::string>& associations
  ) {
    std::vector<std::string> result;
    const std::optional<std::string> primary = primaryMime(category);
    if (primary.has_value()) {
      if (const std::optional<std::string> explicitChoice = mime_apps::explicitDefault(*primary);
          explicitChoice.has_value() && catalog.byId.contains(*explicitChoice)) {
        result.push_back(*explicitChoice);
      }
    }

    std::vector<const desktop_entry::App*> rest;
    const auto addRest = [&](std::string_view id) {
      if (std::ranges::find(result, id) != result.end()) {
        return;
      }
      const desktop_entry::App* app = desktop_entry::find(catalog, id);
      if (app == nullptr
          || std::ranges::any_of(rest, [app](const desktop_entry::App* existing) {
               return existing->id == app->id;
             })) {
        return;
      }
      rest.push_back(app);
    };
    for (const std::string& id : associations) {
      addRest(id);
    }
    std::ranges::sort(rest, [](const desktop_entry::App* lhs, const desktop_entry::App* rhs) {
      if (lhs->noDisplay != rhs->noDisplay) {
        return !lhs->noDisplay;
      }
      const std::string lhsName = lower(lhs->name);
      const std::string rhsName = lower(rhs->name);
      if (lhsName != rhsName) {
        return lhsName < rhsName;
      }
      return lhs->id < rhs->id;
    });
    for (const desktop_entry::App* app : rest) {
      result.push_back(app->id);
    }
    return result;
  }

  std::optional<std::string>
  effectiveChoice(const Category& category, const desktop_entry::Catalog& catalog) {
    const std::optional<std::string> primary = primaryMime(category);
    if (!primary.has_value()) {
      return std::nullopt;
    }

    if (const std::optional<std::string> explicitChoice = mime_apps::explicitDefault(*primary);
        explicitChoice.has_value() && catalog.byId.contains(*explicitChoice)) {
      return explicitChoice;
    }
    if (const std::optional<std::string> effective = mime_apps::effectiveDefault(*primary, catalog);
        effective.has_value()) {
      return effective;
    }
    for (const std::string& id : mime_apps::associationsFor(*primary, catalog)) {
      if (catalog.byId.contains(id)) {
        return id;
      }
    }
    return std::nullopt;
  }

  std::vector<settings::FileEdit>
  fileEdits(const Draft& draft, const desktop_entry::Catalog& catalog) {
    std::vector<settings::FileEdit> edits;
    for (const Category& category : categories()) {
      const std::optional<std::string> choice = choiceFor(draft.choices, category.id);
      const std::optional<std::string> loaded = choiceFor(draft.loadedChoices, category.id);
      if (!draft.resetRequested && choice == loaded) {
        continue;
      }

      if (!choice.has_value()) {
        for (const std::string& mime : category.mimeTypes) {
          edits.push_back(mime_apps::fileEdits(mime, std::nullopt));
        }
        continue;
      }

      const desktop_entry::App* app = desktop_entry::find(catalog, *choice);
      if (app == nullptr) {
        continue;
      }
      for (std::size_t i = 0; i < category.mimeTypes.size(); ++i) {
        const std::string& mime = category.mimeTypes[i];
        const bool supported = i == 0 || std::ranges::find(app->mimeTypes, mime) != app->mimeTypes.end();
        if (supported) {
          edits.push_back(mime_apps::fileEdits(mime, choice));
        }
      }
    }
    return edits;
  }

} // namespace default_apps
