#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ini {

  [[nodiscard]] std::optional<std::string>
  get(std::string_view text, std::string_view section, std::string_view key);

  // Unique keys in the first matching section, in file order.
  [[nodiscard]] std::vector<std::string> keys(std::string_view text, std::string_view section);

  // Replaces the first matching key in the first matching section. A new key is
  // inserted at the end of the section, or a new section is appended. An inline
  // comment on a replaced key line is dropped. Returns whether text changed.
  [[nodiscard]] bool setKey(
      std::string& text, std::string_view section, std::string_view key, std::string_view value
  );

  // Removes the first matching key in the first matching section. Returns
  // whether text changed.
  [[nodiscard]] bool removeKey(std::string& text, std::string_view section, std::string_view key);

} // namespace ini
