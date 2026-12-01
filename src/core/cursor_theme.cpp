#include "core/cursor_theme.h"

#include "core/file_io.h"
#include "core/ini.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

  constexpr std::uint32_t kImageChunkType = 0xfffd0002U;
  constexpr int kMaxDimension = 1024;
  constexpr std::uint64_t kMaxPixels = 4U * 1024U * 1024U;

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

  bool regularFile(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec) && !ec;
  }

  bool directory(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::is_directory(path, ec) && !ec;
  }

  std::optional<std::uint32_t> readU32(const std::string& data, std::uint64_t offset) {
    if (offset + 4 > data.size()) {
      return std::nullopt;
    }
    std::uint32_t value = 0;
    std::memcpy(&value, data.data() + offset, sizeof(value));
    return value;
  }

  std::uint8_t unpremultiply(std::uint8_t channel, std::uint8_t alpha) {
    const unsigned value = (static_cast<unsigned>(channel) * 255U + alpha / 2U) / alpha;
    return static_cast<std::uint8_t>(std::min(value, 255U));
  }

} // namespace

namespace cursor_theme {

  std::vector<Theme> discover(const std::vector<std::filesystem::path>& baseDirs) {
    std::vector<Theme> themes;
    std::unordered_map<std::string, std::size_t> byId;

    for (const std::filesystem::path& base : baseDirs) {
      std::error_code ec;
      if (!directory(base)) {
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
        if (!directory(entry / "cursors")) {
          continue;
        }

        Theme theme;
        theme.id = entry.filename().string();
        theme.name = theme.id;

        std::string text;
        if (regularFile(entry / "index.theme") && files::readText(entry / "index.theme", text, nullptr)) {
          const std::string name = trimQuotes(ini::get(text, "Icon Theme", "Name").value_or(""));
          if (!name.empty()) {
            theme.name = name;
          }
          theme.inherits =
              splitList(trimQuotes(ini::get(text, "Icon Theme", "Inherits").value_or("")));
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
        appendUnique(existing.inherits, theme.inherits);
        if ((existing.name.empty() || existing.name == existing.id) && theme.name != theme.id) {
          existing.name = std::move(theme.name);
        }
      }
    }
    return themes;
  }

  std::optional<std::filesystem::path>
  findCursor(const std::vector<Theme>& themes, std::string_view themeId, std::string_view name) {
    std::unordered_map<std::string, const Theme*> byId;
    for (const Theme& theme : themes) {
      byId.emplace(theme.id, &theme);
    }

    const auto search = [&byId](std::string_view start, std::string_view cursorName) {
      std::set<std::string> visiting;
      std::function<std::optional<std::filesystem::path>(std::string_view)> visit =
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
        for (const std::filesystem::path& root : theme.roots) {
          const std::filesystem::path path = root / "cursors" / std::string(cursorName);
          if (regularFile(path)) {
            return path;
          }
        }
        for (const std::string& inherited : theme.inherits) {
          if (auto path = visit(inherited); path.has_value()) {
            return path;
          }
        }
        return std::nullopt;
      };
      return visit(start);
    };

    if (auto path = search(themeId, name); path.has_value()) {
      return path;
    }
    if (name != "default") {
      return search(themeId, "default");
    }
    return std::nullopt;
  }

  std::optional<Image> load(const std::filesystem::path& path, int preferredSize) {
    std::string data;
    if (!files::readText(path, data, nullptr)) {
      return std::nullopt;
    }
    if (data.size() < 16 || data.compare(0, 4, "Xcur") != 0) {
      return std::nullopt;
    }

    const std::optional<std::uint32_t> headerSize = readU32(data, 4);
    const std::optional<std::uint32_t> version = readU32(data, 8);
    const std::optional<std::uint32_t> tocCount = readU32(data, 12);
    if (!headerSize.has_value() || !version.has_value() || !tocCount.has_value()) {
      return std::nullopt;
    }
    if (*headerSize < 16 || *headerSize > data.size() || *version < 1 || *tocCount == 0
        || *tocCount > 8192) {
      return std::nullopt;
    }
    const std::uint64_t tocBytes = static_cast<std::uint64_t>(*tocCount) * 12U;
    if (static_cast<std::uint64_t>(*headerSize) + tocBytes > data.size()) {
      return std::nullopt;
    }

    struct Candidate {
      std::uint32_t nominal = 0;
      Image image;
    };
    std::vector<Candidate> candidates;

    for (std::uint32_t i = 0; i < *tocCount; ++i) {
      const std::uint64_t toc = static_cast<std::uint64_t>(*headerSize) + static_cast<std::uint64_t>(i) * 12U;
      const std::optional<std::uint32_t> type = readU32(data, toc);
      const std::optional<std::uint32_t> subtype = readU32(data, toc + 4);
      const std::optional<std::uint32_t> position = readU32(data, toc + 8);
      if (!type.has_value() || !subtype.has_value() || !position.has_value() || *type != kImageChunkType) {
        continue;
      }

      const std::uint64_t chunk = *position;
      if (chunk + 36U > data.size()) {
        continue;
      }
      const std::optional<std::uint32_t> chunkHeader = readU32(data, chunk);
      const std::optional<std::uint32_t> chunkType = readU32(data, chunk + 4);
      const std::optional<std::uint32_t> chunkSubtype = readU32(data, chunk + 8);
      const std::optional<std::uint32_t> chunkVersion = readU32(data, chunk + 12);
      const std::optional<std::uint32_t> widthValue = readU32(data, chunk + 16);
      const std::optional<std::uint32_t> heightValue = readU32(data, chunk + 20);
      const std::optional<std::uint32_t> hotspotXValue = readU32(data, chunk + 24);
      const std::optional<std::uint32_t> hotspotYValue = readU32(data, chunk + 28);
      if (!chunkHeader.has_value() || !chunkType.has_value() || !chunkSubtype.has_value()
          || !chunkVersion.has_value() || !widthValue.has_value() || !heightValue.has_value()
          || !hotspotXValue.has_value() || !hotspotYValue.has_value()) {
        continue;
      }
      if (*chunkHeader < 36 || chunk + *chunkHeader > data.size() || *chunkType != kImageChunkType
          || *chunkVersion < 1 || *chunkSubtype == 0) {
        continue;
      }
      const std::uint32_t width = *widthValue;
      const std::uint32_t height = *heightValue;
      if (width == 0 || height == 0 || width > kMaxDimension || height > kMaxDimension) {
        continue;
      }
      const std::uint64_t pixels = static_cast<std::uint64_t>(width) * height;
      if (pixels > kMaxPixels) {
        continue;
      }
      const std::uint64_t pixelBytes = pixels * 4U;
      const std::uint64_t pixelOffset = chunk + *chunkHeader;
      if (pixelOffset + pixelBytes > data.size()) {
        continue;
      }

      Image image;
      image.width = static_cast<int>(width);
      image.height = static_cast<int>(height);
      image.hotspotX = static_cast<int>(std::min(*hotspotXValue, width - 1));
      image.hotspotY = static_cast<int>(std::min(*hotspotYValue, height - 1));
      image.rgba.resize(static_cast<std::size_t>(pixelBytes));

      for (std::uint64_t pixel = 0; pixel < pixels; ++pixel) {
        const std::optional<std::uint32_t> value = readU32(data, pixelOffset + pixel * 4U);
        if (!value.has_value()) {
          break;
        }
        const std::uint8_t alpha = static_cast<std::uint8_t>((*value >> 24) & 0xffU);
        std::uint8_t red = static_cast<std::uint8_t>((*value >> 16) & 0xffU);
        std::uint8_t green = static_cast<std::uint8_t>((*value >> 8) & 0xffU);
        std::uint8_t blue = static_cast<std::uint8_t>(*value & 0xffU);
        if (alpha == 0) {
          red = 0;
          green = 0;
          blue = 0;
        } else if (alpha < 255) {
          red = unpremultiply(red, alpha);
          green = unpremultiply(green, alpha);
          blue = unpremultiply(blue, alpha);
        }
        const std::size_t offset = static_cast<std::size_t>(pixel * 4U);
        image.rgba[offset] = red;
        image.rgba[offset + 1] = green;
        image.rgba[offset + 2] = blue;
        image.rgba[offset + 3] = alpha;
      }
      candidates.push_back(Candidate{.nominal = *chunkSubtype, .image = std::move(image)});
    }

    if (candidates.empty()) {
      return std::nullopt;
    }

    const std::uint32_t preferred = preferredSize <= 0 ? 24U : static_cast<std::uint32_t>(preferredSize);
    std::size_t best = 0;
    std::uint64_t bestDistance =
        static_cast<std::uint64_t>(candidates.front().nominal > preferred
                                       ? candidates.front().nominal - preferred
                                       : preferred - candidates.front().nominal);
    for (std::size_t i = 1; i < candidates.size(); ++i) {
      const std::uint64_t distance = candidates[i].nominal > preferred
          ? static_cast<std::uint64_t>(candidates[i].nominal) - preferred
          : static_cast<std::uint64_t>(preferred) - candidates[i].nominal;
      if (distance < bestDistance
          || (distance == bestDistance && candidates[i].nominal > candidates[best].nominal)) {
        best = i;
        bestDistance = distance;
      }
    }
    return std::move(candidates[best].image);
  }

} // namespace cursor_theme
