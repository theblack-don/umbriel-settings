#include "core/ini.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace {

  std::string trim(std::string_view text) {
    const std::size_t begin = text.find_first_not_of(" \t\r");
    if (begin == std::string_view::npos) {
      return {};
    }
    const std::size_t end = text.find_last_not_of(" \t\r");
    return std::string(text.substr(begin, end - begin + 1));
  }

  std::vector<std::string> splitLines(std::string_view text) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start <= text.size()) {
      const std::size_t end = text.find('\n', start);
      lines.emplace_back(text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
      if (end == std::string_view::npos) {
        break;
      }
      start = end + 1;
    }
    return lines;
  }

  std::string joinLines(const std::vector<std::string>& lines) {
    std::string text;
    for (std::size_t i = 0; i < lines.size(); ++i) {
      if (i != 0) {
        text.push_back('\n');
      }
      text += lines[i];
    }
    return text;
  }

  std::string_view trimView(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r')) {
      text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
      text.remove_suffix(1);
    }
    return text;
  }

  bool sectionName(std::string_view line, std::string& name) {
    const std::string_view trimmed = trimView(line);
    if (trimmed.size() < 2 || trimmed.front() != '[') {
      return false;
    }
    const std::size_t close = trimmed.find(']');
    if (close == std::string_view::npos) {
      return false;
    }
    name = trim(trimmed.substr(1, close - 1));
    return true;
  }

  bool keyLine(std::string_view line, std::string& key, std::string& value) {
    const std::string_view trimmed = trimView(line);
    if (trimmed.empty() || trimmed.front() == '#' || trimmed.front() == ';' || trimmed.front() == '[') {
      return false;
    }
    const std::size_t equals = trimmed.find('=');
    if (equals == std::string_view::npos) {
      return false;
    }
    key = trim(trimmed.substr(0, equals));
    value = trim(trimmed.substr(equals + 1));
    return !key.empty();
  }

  std::string lineEnding(std::string_view line) {
    return !line.empty() && line.back() == '\r' ? "\r" : "";
  }

  std::string indentation(std::string_view line) {
    const std::size_t first = line.find_first_not_of(" \t");
    return first == std::string_view::npos ? std::string{} : std::string(line.substr(0, first));
  }

} // namespace

namespace ini {

  std::optional<std::string> get(std::string_view text, std::string_view section, std::string_view key) {
    bool targetSeen = false;
    for (const std::string& line : splitLines(text)) {
      std::string foundSection;
      if (sectionName(line, foundSection)) {
        if (targetSeen) {
          break;
        }
        if (foundSection == section) {
          targetSeen = true;
        }
        continue;
      }
      if (!targetSeen) {
        continue;
      }
      std::string foundKey;
      std::string value;
      if (keyLine(line, foundKey, value) && foundKey == key) {
        return value;
      }
    }
    return std::nullopt;
  }

  std::vector<std::string> keys(std::string_view text, std::string_view section) {
    std::vector<std::string> result;
    bool targetSeen = false;
    for (const std::string& line : splitLines(text)) {
      std::string foundSection;
      if (sectionName(line, foundSection)) {
        if (targetSeen) {
          break;
        }
        if (foundSection == section) {
          targetSeen = true;
        }
        continue;
      }
      if (!targetSeen) {
        continue;
      }
      std::string foundKey;
      std::string value;
      if (keyLine(line, foundKey, value) && std::ranges::find(result, foundKey) == result.end()) {
        result.push_back(std::move(foundKey));
      }
    }
    return result;
  }

  bool setKey(std::string& text, std::string_view section, std::string_view key, std::string_view value) {
    std::vector<std::string> lines = splitLines(text);
    bool targetSeen = false;
    std::size_t sectionStart = std::string::npos;
    std::size_t sectionEnd = std::string::npos;
    std::size_t lastContent = std::string::npos;

    for (std::size_t i = 0; i < lines.size(); ++i) {
      std::string foundSection;
      if (sectionName(lines[i], foundSection)) {
        if (targetSeen) {
          sectionEnd = lastContent + 1;
          break;
        }
        if (foundSection == section) {
          targetSeen = true;
          sectionStart = i;
          lastContent = i;
        }
        continue;
      }
      if (!targetSeen) {
        continue;
      }
      if (!trimView(lines[i]).empty()) {
        lastContent = i;
      }
      std::string foundKey;
      std::string foundValue;
      if (!keyLine(lines[i], foundKey, foundValue) || foundKey != key) {
        continue;
      }
      std::string replacement = indentation(lines[i]) + std::string(key) + "=" + std::string(value)
          + lineEnding(lines[i]);
      if (replacement == lines[i]) {
        return false;
      }
      lines[i] = std::move(replacement);
      text = joinLines(lines);
      return true;
    }

    if (sectionStart == std::string::npos) {
      if (!text.empty()) {
        if (text.back() != '\n') {
          text.push_back('\n');
        }
        if (text.size() < 2 || text.compare(text.size() - 2, 2, "\n\n") != 0) {
          text.push_back('\n');
        }
      }
      text += "[" + std::string(section) + "]\n" + std::string(key) + "=" + std::string(value) + "\n";
      return true;
    }

    if (sectionEnd == std::string::npos) {
      sectionEnd = lastContent + 1;
    }
    const std::string inserted = std::string(key) + "=" + std::string(value)
        + lineEnding(lines[sectionStart]);
    lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(sectionEnd), inserted);
    text = joinLines(lines);
    return true;
  }

  bool removeKey(std::string& text, std::string_view section, std::string_view key) {
    std::vector<std::string> lines = splitLines(text);
    bool targetSeen = false;
    for (std::size_t i = 0; i < lines.size(); ++i) {
      std::string foundSection;
      if (sectionName(lines[i], foundSection)) {
        if (targetSeen) {
          break;
        }
        if (foundSection == section) {
          targetSeen = true;
        }
        continue;
      }
      if (!targetSeen) {
        continue;
      }
      std::string foundKey;
      std::string foundValue;
      if (keyLine(lines[i], foundKey, foundValue) && foundKey == key) {
        lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(i));
        text = joinLines(lines);
        return true;
      }
    }
    return false;
  }

} // namespace ini
