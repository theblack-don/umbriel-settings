#include "core/icon_theme.h"

#include "core/file_io.h"
#include "core/ini.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <functional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

  std::string trim(std::string_view text) {
    const std::size_t begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string_view::npos) {
      return {};
    }
    const std::size_t end = text.find_last_not_of(" \t\r\n");
    return std::string(text.substr(begin, end - begin + 1));
  }

  std::string trimQuotes(std::string value) {
    if (value.size() >= 2
        && ((value.front() == '"' && value.back() == '"') || (value.front() == '\'' && value.back() == '\''))) {
      value = value.substr(1, value.size() - 2);
    }
    return value;
  }

  std::vector<std::string> splitList(std::string_view text) {
    std::vector<std::string> values;
    std::size_t start = 0;
    while (start <= text.size()) {
      const std::size_t comma = text.find(',', start);
      std::string value = trim(text.substr(start, comma == std::string_view::npos ? std::string_view::npos
                                                                                  : comma - start));
      value = trimQuotes(std::move(value));
      if (!value.empty()) {
        values.push_back(std::move(value));
      }
      if (comma == std::string_view::npos) {
        break;
      }
      start = comma + 1;
    }
    return values;
  }

  bool parseBool(std::string_view text) {
    return text == "true" || text == "True" || text == "TRUE" || text == "1";
  }

  void appendUnique(std::vector<std::string>& target, const std::vector<std::string>& values) {
    for (const std::string& value : values) {
      if (std::ranges::find(target, value) == target.end()) {
        target.push_back(value);
      }
    }
  }

  void appendRoot(std::vector<std::filesystem::path>& target, const std::filesystem::path& root) {
    const std::string normalized = root.lexically_normal().string();
    for (const std::filesystem::path& existing : target) {
      if (existing.lexically_normal().string() == normalized) {
        return;
      }
    }
    target.push_back(root);
  }

  struct Candidate {
    std::string entry;
    int size = 0;
    int scale = 1;
    bool scalable = false;
    bool hasContext = false;
  };

  std::optional<Candidate> parseDirectory(std::string_view entry) {
    Candidate candidate;
    candidate.entry = std::string(entry);

    const auto parsePositive = [](std::string_view text) -> std::optional<int> {
      if (text.empty()) {
        return std::nullopt;
      }
      int value = 0;
      const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
      if (error != std::errc{} || end != text.data() + text.size() || value <= 0) {
        return std::nullopt;
      }
      return value;
    };

    bool sizeFound = false;
    std::size_t start = 0;
    while (start <= entry.size()) {
      const std::size_t slash = entry.find('/', start);
      const std::string component = trim(entry.substr(
          start, slash == std::string_view::npos ? std::string_view::npos : slash - start
      ));
      start = slash == std::string_view::npos ? entry.size() + 1 : slash + 1;
      if (component.empty()) {
        continue;
      }

      std::string base = component;
      int scale = 1;
      bool scaleValid = true;
      if (const std::size_t at = component.find('@'); at != std::string::npos) {
        base = component.substr(0, at);
        std::string scaleText = component.substr(at + 1);
        if (!scaleText.empty() && (scaleText.back() == 'x' || scaleText.back() == 'X')) {
          scaleText.pop_back();
        }
        if (const std::optional<int> parsed = parsePositive(scaleText); parsed.has_value()) {
          scale = *parsed;
        } else {
          scaleValid = false;
        }
      }

      bool isScalable = false;
      bool isSize = false;
      int size = 0;
      if (scaleValid && (base == "scalable" || base == "symbolic")) {
        isScalable = true;
        isSize = true;
      } else if (scaleValid) {
        const std::size_t x = base.find('x');
        if (x == std::string::npos) {
          if (const std::optional<int> parsed = parsePositive(base); parsed.has_value()) {
            size = *parsed;
            isSize = true;
          }
        } else {
          const std::optional<int> width = parsePositive(std::string_view(base).substr(0, x));
          const std::optional<int> height = parsePositive(std::string_view(base).substr(x + 1));
          if (width.has_value() && height.has_value()) {
            size = std::max(*width, *height);
            isSize = true;
          }
        }
      }

      if (isSize && !sizeFound) {
        sizeFound = true;
        candidate.scalable = isScalable;
        candidate.size = size;
        candidate.scale = scale;
      } else {
        candidate.hasContext = true;
      }
    }

    if (!sizeFound) {
      return std::nullopt;
    }
    return candidate;
  }

  bool regularFile(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec) && !ec;
  }

  std::optional<std::filesystem::path> checkDirectory(
      const std::filesystem::path& directory, std::string_view name, bool scanContexts
  ) {
    for (const std::string_view extension : {".png", ".svg"}) {
      const std::filesystem::path file = directory / (std::string(name) + std::string(extension));
      if (regularFile(file)) {
        return file;
      }
    }
    if (!scanContexts) {
      return std::nullopt;
    }

    std::error_code ec;
    std::vector<std::filesystem::path> contexts;
    for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
      if (it->is_directory(ec) && !ec) {
        contexts.push_back(it->path());
      }
    }
    std::ranges::sort(contexts);
    for (const std::filesystem::path& context : contexts) {
      for (const std::string_view extension : {".png", ".svg"}) {
        const std::filesystem::path file = context / (std::string(name) + std::string(extension));
        if (regularFile(file)) {
          return file;
        }
      }
    }
    return std::nullopt;
  }

  std::vector<Candidate> candidatesFor(const icon_theme::Theme& theme) {
    std::vector<Candidate> candidates;
    const auto addEntries = [&candidates](const std::vector<std::string>& entries) {
      for (const std::string& entry : entries) {
        if (auto candidate = parseDirectory(entry); candidate.has_value()) {
          candidates.push_back(std::move(*candidate));
        }
      }
    };
    addEntries(theme.directories);
    addEntries(theme.scaledDirectories);

    if (!candidates.empty()) {
      return candidates;
    }

    for (const std::filesystem::path& root : theme.roots) {
      std::error_code ec;
      for (std::filesystem::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_directory(ec) || ec) {
          continue;
        }
        const std::string entry = it->path().filename().string();
        if (auto candidate = parseDirectory(entry); candidate.has_value()) {
          candidates.push_back(std::move(*candidate));
        }
      }
    }
    return candidates;
  }

  std::optional<std::filesystem::path> findInTheme(
      const icon_theme::Theme& theme, std::string_view name, int size, int scale
  ) {
    std::vector<Candidate> candidates = candidatesFor(theme);
    std::stable_sort(candidates.begin(), candidates.end(), [size, scale](const Candidate& lhs, const Candidate& rhs) {
      const bool lhsExact = !lhs.scalable && lhs.size == size;
      const bool rhsExact = !rhs.scalable && rhs.size == size;
      if (lhsExact != rhsExact) {
        return lhsExact;
      }
      if (lhs.scalable != rhs.scalable) {
        return !lhs.scalable;
      }
      const int lhsDistance = std::abs(lhs.size - size);
      const int rhsDistance = std::abs(rhs.size - size);
      if (lhsDistance != rhsDistance) {
        return lhsDistance < rhsDistance;
      }
      const bool lhsScale = lhs.scale == scale;
      const bool rhsScale = rhs.scale == scale;
      if (lhsScale != rhsScale) {
        return lhsScale;
      }
      return lhs.size > rhs.size;
    });

    for (const Candidate& candidate : candidates) {
      for (const std::filesystem::path& root : theme.roots) {
        if (auto icon = checkDirectory(root / candidate.entry, name, !candidate.hasContext); icon.has_value()) {
          return icon;
        }
      }
    }
    return std::nullopt;
  }

} // namespace

namespace icon_theme {

  std::vector<Theme> discover(const std::vector<std::filesystem::path>& baseDirs) {
    std::vector<Theme> themes;
    std::unordered_map<std::string, std::size_t> byId;

    for (const std::filesystem::path& base : baseDirs) {
      std::error_code ec;
      if (!std::filesystem::is_directory(base, ec) || ec) {
        continue;
      }

      std::vector<std::filesystem::path> entries;
      for (std::filesystem::directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_directory(ec) && !ec) {
          entries.push_back(it->path());
        }
      }
      std::ranges::sort(entries, [](const std::filesystem::path& lhs, const std::filesystem::path& rhs) {
        return lhs.filename().string() < rhs.filename().string();
      });

      for (const std::filesystem::path& entry : entries) {
        const std::filesystem::path indexPath = entry / "index.theme";
        if (!regularFile(indexPath)) {
          continue;
        }
        std::string text;
        if (!files::readText(indexPath, text, nullptr)) {
          continue;
        }

        Theme theme;
        theme.id = entry.filename().string();
        theme.name = trimQuotes(ini::get(text, "Icon Theme", "Name").value_or(theme.id));
        theme.comment = trimQuotes(ini::get(text, "Icon Theme", "Comment").value_or(""));
        theme.example = trimQuotes(ini::get(text, "Icon Theme", "Example").value_or(""));
        theme.hidden = parseBool(trimQuotes(ini::get(text, "Icon Theme", "Hidden").value_or("")));
        theme.directories =
            splitList(trimQuotes(ini::get(text, "Icon Theme", "Directories").value_or("")));
        theme.scaledDirectories =
            splitList(trimQuotes(ini::get(text, "Icon Theme", "ScaledDirectories").value_or("")));
        theme.inherits = splitList(trimQuotes(ini::get(text, "Icon Theme", "Inherits").value_or("")));
        if (theme.directories.empty() && theme.scaledDirectories.empty()) {
          // Cursor-only themes have a cursors/ directory but no icon directories.
          continue;
        }
        appendRoot(theme.roots, entry);

        const auto found = byId.find(theme.id);
        if (found == byId.end()) {
          byId.emplace(theme.id, themes.size());
          themes.push_back(std::move(theme));
          continue;
        }

        Theme& existing = themes[found->second];
        for (const std::filesystem::path& root : theme.roots) {
          appendRoot(existing.roots, root);
        }
        appendUnique(existing.directories, theme.directories);
        appendUnique(existing.scaledDirectories, theme.scaledDirectories);
        appendUnique(existing.inherits, theme.inherits);
        if (existing.name.empty()) {
          existing.name = std::move(theme.name);
        }
        if (existing.comment.empty()) {
          existing.comment = std::move(theme.comment);
        }
        if (existing.example.empty()) {
          existing.example = std::move(theme.example);
        }
        existing.hidden = existing.hidden || theme.hidden;
      }
    }
    return themes;
  }

  std::optional<std::filesystem::path>
  findIconInTheme(const Theme& theme, std::string_view name, int size, int scale) {
    return findInTheme(theme, name, size, scale);
  }

  std::optional<std::filesystem::path> findIcon(
      const std::vector<Theme>& themes, std::string_view themeId, std::string_view name, int size, int scale
  ) {
    std::unordered_map<std::string, const Theme*> byId;
    for (const Theme& theme : themes) {
      byId.emplace(theme.id, &theme);
    }

    std::set<std::string> visiting;
    std::function<std::optional<std::filesystem::path>(std::string_view)> search =
        [&](std::string_view id) -> std::optional<std::filesystem::path> {
      if (id.empty() || visiting.contains(std::string(id))) {
        return std::nullopt;
      }
      const auto found = byId.find(std::string(id));
      if (found == byId.end()) {
        return std::nullopt;
      }
      visiting.emplace(id);
      const Theme& theme = *found->second;
      if (auto icon = findInTheme(theme, name, size, scale); icon.has_value()) {
        return icon;
      }
      for (const std::string& inherited : theme.inherits) {
        if (auto icon = search(inherited); icon.has_value()) {
          return icon;
        }
      }
      return std::nullopt;
    };

    if (auto icon = search(themeId.empty() ? "hicolor" : themeId); icon.has_value()) {
      return icon;
    }
    if (themeId != "hicolor") {
      if (auto icon = search("hicolor"); icon.has_value()) {
        return icon;
      }
    }

    std::vector<std::filesystem::path> pixmapDirs;
    const auto addPixmapDir = [&pixmapDirs](const std::filesystem::path& dir) {
      if (std::ranges::find(pixmapDirs, dir) == pixmapDirs.end()) {
        pixmapDirs.push_back(dir);
      }
    };
    for (const Theme& theme : themes) {
      for (const std::filesystem::path& root : theme.roots) {
        addPixmapDir(root.parent_path() / "pixmaps");
      }
    }
    addPixmapDir("/usr/share/pixmaps");
    for (const std::filesystem::path& directory : pixmapDirs) {
      if (auto icon = checkDirectory(directory, name, false); icon.has_value()) {
        return icon;
      }
    }
    return std::nullopt;
  }

} // namespace icon_theme
