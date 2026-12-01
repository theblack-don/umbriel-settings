#pragma once

#include <nlohmann/json.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace schema {

  enum class Kind {
    Bool,
    Int,
    Float,
    String,
    Enum,
    Color,
    StringArray,
    IntArray,
    FloatArray,
    IntOrString,
    IntOrStringArray,
    StringOrStringArray,
    FloatOrTable,
    StringOrTable,
    Table,
    Map,
    ArrayOfTables,
    EnumOrArray,
    Unknown,
  };

  struct Option {
    std::string path;
    Kind kind = Kind::Unknown;
    std::string format;
    std::optional<double> min;
    std::optional<double> max;
    std::vector<std::string> values;
    nlohmann::json defaultValue;
    bool hasDefault = false;
  };

  struct Catalog {
    std::string version;
    std::string revision;
    std::vector<Option> options;
    std::unordered_map<std::string, std::size_t> byPath;

    [[nodiscard]] const Option* find(std::string_view path) const;
    // Ordered leaf options under prefix, excluding containers and placeholder paths.
    [[nodiscard]] std::vector<const Option*> leaves(std::string_view prefix = {}) const;
  };

  struct Result {
    Catalog catalog;
    std::string error;

    [[nodiscard]] bool ok() const noexcept { return error.empty(); }
  };

  [[nodiscard]] Kind kindFromType(std::string_view type);
  [[nodiscard]] std::string_view kindName(Kind kind);
  [[nodiscard]] bool isContainer(Kind kind);
  [[nodiscard]] bool isPlaceholderPath(std::string_view path);

  [[nodiscard]] Result parse(std::string_view json);
  [[nodiscard]] Result load();

} // namespace schema
