#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace gsettings {

  struct Result {
    bool ok = false;
    std::string error;
  };

  struct StringResult {
    bool ok = false;
    std::string error;
    std::string value;
  };

  struct IntResult {
    bool ok = false;
    std::string error;
    int value = 0;
  };

  struct Edit {
    std::string schema;
    std::string key;
    std::optional<std::string> value;
    // When true, applyInt is used and value is ignored.
    bool isInt = false;
    std::optional<int> intValue;
  };

  [[nodiscard]] bool available(std::string_view schema, std::string_view key);
  [[nodiscard]] StringResult readString(std::string_view schema, std::string_view key);
  [[nodiscard]] IntResult readInt(std::string_view schema, std::string_view key);

  // std::nullopt resets the key to its schema default.
  [[nodiscard]] Result applyString(
      std::string_view schema, std::string_view key, const std::optional<std::string>& value
  );
  [[nodiscard]] Result applyInt(std::string_view schema, std::string_view key, const std::optional<int>& value);

} // namespace gsettings
