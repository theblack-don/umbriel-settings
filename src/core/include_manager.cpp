#include "core/include_manager.h"

#include "core/file_io.h"
#include "core/log.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <toml++/toml.hpp>
#include <vector>

namespace {

  constexpr Logger kLog("config-edit");

  std::size_t offsetFor(const std::string& text, std::size_t line, std::size_t column) {
    if (line == 0 || column == 0) {
      return 0;
    }
    std::size_t currentLine = 1;
    std::size_t offset = 0;
    while (currentLine < line && offset < text.size()) {
      if (text[offset] == '\n') {
        ++currentLine;
      }
      ++offset;
    }
    return std::min(text.size(), offset + column - 1);
  }

  std::string tomlQuote(std::string_view value) {
    std::string out = "\"";
    for (const char c : value) {
      if (c == '\\' || c == '"') {
        out.push_back('\\');
      }
      out.push_back(c);
    }
    out.push_back('"');
    return out;
  }

  bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

  // Finds the matching ']' for an array whose opening '[' is at `start`.
  // Skips comments and both TOML string forms. Returns npos on malformed input.
  std::size_t findArrayEnd(const std::string& text, std::size_t start) {
    if (start >= text.size() || text[start] != '[') {
      return std::string::npos;
    }
    int depth = 0;
    bool basicString = false;
    bool literalString = false;
    bool escape = false;
    bool comment = false;

    for (std::size_t i = start; i < text.size(); ++i) {
      const char c = text[i];
      if (comment) {
        if (c == '\n') {
          comment = false;
        }
        continue;
      }
      if (basicString) {
        if (escape) {
          escape = false;
        } else if (c == '\\') {
          escape = true;
        } else if (c == '"') {
          basicString = false;
        }
        continue;
      }
      if (literalString) {
        if (c == '\'') {
          literalString = false;
        }
        continue;
      }
      if (c == '#') {
        comment = true;
        continue;
      }
      if (c == '"') {
        basicString = true;
        continue;
      }
      if (c == '\'') {
        literalString = true;
        continue;
      }
      if (c == '[') {
        ++depth;
      } else if (c == ']') {
        --depth;
        if (depth == 0) {
          return i;
        }
      }
    }
    return std::string::npos;
  }

  std::size_t lineStart(const std::string& text, std::size_t offset) {
    if (offset == 0) {
      return 0;
    }
    const std::size_t newline = text.rfind('\n', offset - 1);
    return newline == std::string::npos ? 0 : newline + 1;
  }

  std::size_t lastNonSpaceBefore(const std::string& text, std::size_t end) {
    if (end == 0) {
      return 0;
    }
    std::size_t i = end;
    while (i > 0 && isSpace(text[i - 1])) {
      --i;
    }
    return i;
  }

  std::string indentationFor(const std::string& text, std::size_t innerStart, std::size_t arrayEnd) {
    for (std::size_t i = innerStart; i < arrayEnd; ++i) {
      if (isSpace(text[i])) {
        continue;
      }
      const std::size_t start = lineStart(text, i);
      std::size_t indent = start;
      while (indent < i && (text[indent] == ' ' || text[indent] == '\t')) {
        ++indent;
      }
      return text.substr(start, indent - start);
    }
    const std::size_t closingLine = lineStart(text, arrayEnd);
    std::size_t indent = closingLine;
    while (indent < arrayEnd && (text[indent] == ' ' || text[indent] == '\t')) {
      ++indent;
    }
    return text.substr(closingLine, indent - closingLine) + "  ";
  }

  bool ensureFilesArray(
      std::string& text, const toml::node& filesNode, std::string_view fileName, bool& changed, std::string& error
  ) {
    if (!filesNode.is_array()) {
      error = "include.optional.files is not an array";
      return false;
    }
    for (const toml::node& entry : *filesNode.as_array()) {
      const auto value = entry.value<std::string>();
      if (value.has_value() && *value == fileName) {
        changed = false;
        return true;
      }
    }

    const std::size_t valueStart = offsetFor(text, filesNode.source().begin.line, filesNode.source().begin.column);
    std::size_t open = text.find('[', valueStart);
    if (open == std::string::npos) {
      error = "could not locate the [include.optional].files array";
      return false;
    }
    const std::size_t close = findArrayEnd(text, open);
    if (close == std::string::npos) {
      error = "unterminated [include.optional].files array";
      return false;
    }

    const std::string quoted = tomlQuote(fileName);
    const bool multiline = text.find('\n', open) != std::string::npos && text.find('\n', open) < close;
    const std::size_t last = lastNonSpaceBefore(text, close);
    const bool empty = last <= open + 1;
    const bool hasTrailingComma = last > open && text[last - 1] == ',';

    if (multiline) {
      const std::size_t closingLine = lineStart(text, close);
      std::size_t closingIndent = closingLine;
      while (closingIndent < close && (text[closingIndent] == ' ' || text[closingIndent] == '\t')) {
        ++closingIndent;
      }
      const std::string itemIndent = empty ? text.substr(closingLine, closingIndent - closingLine) + "  "
                                           : indentationFor(text, open + 1, close);

      std::string insertion;
      if (!empty && !hasTrailingComma) {
        // Add the separator after the previous value before inserting the new line.
        text.insert(last, ",");
      }
      insertion += itemIndent;
      insertion += quoted;
      insertion += ",\n";
      const std::size_t adjustedCloseLine = lineStart(text, close + (!empty && !hasTrailingComma ? 1 : 0));
      text.insert(adjustedCloseLine, insertion);
    } else {
      std::string insertion;
      if (!empty && !hasTrailingComma) {
        insertion += ", ";
      } else if (!empty) {
        insertion += " ";
      }
      insertion += quoted;
      text.insert(close, insertion);
    }

    changed = true;
    return true;
  }

  bool ensureOptionalTable(std::string& text, std::string_view fileName, bool& changed, std::string& error) {
    // The optional table exists but has no files key. Insert it directly after
    // the table header, matching the file's existing indentation.
    const std::string header = "[include.optional]";
    std::size_t position = 0;
    while ((position = text.find(header, position)) != std::string::npos) {
      const std::size_t line = lineStart(text, position);
      std::size_t first = line;
      while (first < text.size() && (text[first] == ' ' || text[first] == '\t')) {
        ++first;
      }
      const bool isComment = first < text.size() && text[first] == '#';
      if (!isComment) {
        std::size_t end = position + header.size();
        while (end < text.size() && text[end] != '\n') {
          ++end;
        }
        std::string insertion = "\nfiles = [" + tomlQuote(fileName) + "]";
        if (end < text.size() && text[end] == '\n') {
          ++end;
        }
        text.insert(end, insertion + "\n");
        changed = true;
        return true;
      }
      position += header.size();
    }
    error = "could not locate [include.optional]";
    return false;
  }

} // namespace

namespace config_edit {

  bool ensureOptionalIncludeText(
      std::string& text, std::string_view fileName, bool& changed, std::string& error
  ) {
    changed = false;
    try {
      const toml::table document = toml::parse(text);
      const toml::node* include = document.get("include");
      const toml::node* optional = include != nullptr && include->is_table() ? include->as_table()->get("optional")
                                                                            : nullptr;
      if (optional != nullptr && !optional->is_table()) {
        error = "include.optional is not a table";
        return false;
      }
      const toml::node* files = optional != nullptr ? optional->as_table()->get("files") : nullptr;

      if (files != nullptr) {
        if (!ensureFilesArray(text, *files, fileName, changed, error)) {
          return false;
        }
      } else if (optional != nullptr) {
        if (!ensureOptionalTable(text, fileName, changed, error)) {
          return false;
        }
      } else {
        if (!text.empty() && text.back() != '\n') {
          text.push_back('\n');
        }
        text += "\n[include.optional]\nfiles = [";
        text += tomlQuote(fileName);
        text += "]\n";
        changed = true;
      }

      try {
        (void)toml::parse(text);
      } catch (const toml::parse_error& parseError) {
        error = std::format("internal include edit produced invalid TOML: {}", parseError.description());
        return false;
      }
      return true;
    } catch (const toml::parse_error& parseError) {
      error = std::format("failed to parse config: {}", parseError.description());
      return false;
    }
  }

  bool ensureOptionalInclude(
      const std::filesystem::path& configPath, std::string_view fileName, bool& changed, std::string& error
  ) {
    std::string text;
    if (!files::readText(configPath, text, &error)) {
      return false;
    }

    if (!ensureOptionalIncludeText(text, fileName, changed, error)) {
      return false;
    }
    if (!changed) {
      return true;
    }

    const auto backup = files::backupFile(configPath);
    if (!backup.empty()) {
      kLog.info("backed up {} to {}", configPath.string(), backup.string());
    }
    if (!files::writeTextAtomic(configPath, text, &error)) {
      return false;
    }
    return true;
  }

} // namespace config_edit
