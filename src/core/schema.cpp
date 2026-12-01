#include "core/schema.h"

#include "core/command.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

  std::string trim(std::string value) {
    const auto isSpace = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; };
    const auto begin = std::find_if_not(value.begin(), value.end(), isSpace);
    const auto end = std::find_if_not(value.rbegin(), value.rend(), isSpace).base();
    if (begin >= end) {
      return {};
    }
    return std::string(begin, end);
  }

  std::string scalarString(const nlohmann::json& document, std::string_view key) {
    const auto found = document.find(std::string(key));
    if (found == document.end()) {
      return {};
    }
    if (found->is_string()) {
      return found->get<std::string>();
    }
    return found->is_null() ? std::string{} : found->dump();
  }

  bool prefixMatches(std::string_view path, std::string_view prefix) {
    if (prefix.empty()) {
      return true;
    }
    if (path == prefix) {
      return true;
    }
    if (path.size() <= prefix.size() || path.compare(0, prefix.size(), prefix) != 0) {
      return false;
    }
    return prefix.back() == '.' || path[prefix.size()] == '.';
  }

} // namespace

namespace schema {

  Kind kindFromType(std::string_view type) {
    if (type == "bool") {
      return Kind::Bool;
    }
    if (type == "int") {
      return Kind::Int;
    }
    if (type == "float") {
      return Kind::Float;
    }
    if (type == "string") {
      return Kind::String;
    }
    if (type == "enum") {
      return Kind::Enum;
    }
    if (type == "color") {
      return Kind::Color;
    }
    if (type == "string_array") {
      return Kind::StringArray;
    }
    if (type == "int_array") {
      return Kind::IntArray;
    }
    if (type == "float_array") {
      return Kind::FloatArray;
    }
    if (type == "int_or_string") {
      return Kind::IntOrString;
    }
    if (type == "int_or_string_array") {
      return Kind::IntOrStringArray;
    }
    if (type == "string_or_string_array") {
      return Kind::StringOrStringArray;
    }
    if (type == "float_or_table") {
      return Kind::FloatOrTable;
    }
    if (type == "string_or_table") {
      return Kind::StringOrTable;
    }
    if (type == "table") {
      return Kind::Table;
    }
    if (type == "map") {
      return Kind::Map;
    }
    if (type == "array_of_tables") {
      return Kind::ArrayOfTables;
    }
    if (type == "enum_or_array") {
      return Kind::EnumOrArray;
    }
    return Kind::Unknown;
  }

  std::string_view kindName(Kind kind) {
    switch (kind) {
    case Kind::Bool:
      return "bool";
    case Kind::Int:
      return "int";
    case Kind::Float:
      return "float";
    case Kind::String:
      return "string";
    case Kind::Enum:
      return "enum";
    case Kind::Color:
      return "color";
    case Kind::StringArray:
      return "string array";
    case Kind::IntArray:
      return "int array";
    case Kind::FloatArray:
      return "float array";
    case Kind::IntOrString:
      return "int or string";
    case Kind::IntOrStringArray:
      return "int or string array";
    case Kind::StringOrStringArray:
      return "string or string array";
    case Kind::FloatOrTable:
      return "float or table";
    case Kind::StringOrTable:
      return "string or table";
    case Kind::Table:
      return "table";
    case Kind::Map:
      return "map";
    case Kind::ArrayOfTables:
      return "array of tables";
    case Kind::EnumOrArray:
      return "enum or array";
    case Kind::Unknown:
      break;
    }
    return "unknown";
  }

  bool isContainer(Kind kind) {
    return kind == Kind::Table || kind == Kind::Map || kind == Kind::ArrayOfTables;
  }

  bool isPlaceholderPath(std::string_view path) {
    return path.find('<') != std::string_view::npos || path.find('>') != std::string_view::npos
        || path.find("[]") != std::string_view::npos;
  }

  const Option* Catalog::find(std::string_view path) const {
    const auto found = byPath.find(std::string(path));
    return found == byPath.end() ? nullptr : &options[found->second];
  }

  std::vector<const Option*> Catalog::leaves(std::string_view prefix) const {
    std::vector<const Option*> result;
    for (const Option& option : options) {
      if (isContainer(option.kind) || isPlaceholderPath(option.path)) {
        continue;
      }
      if (prefixMatches(option.path, prefix)) {
        result.push_back(&option);
      }
    }
    return result;
  }

  Result parse(std::string_view json) {
    Result result;
    try {
      const nlohmann::json document = nlohmann::json::parse(json);
      result.catalog.version = scalarString(document, "version");
      result.catalog.revision = scalarString(document, "revision");

      const auto options = document.find("options");
      if (options == document.end() || !options->is_array()) {
        result.error = "schema document does not contain an options array";
        return result;
      }

      for (const nlohmann::json& entry : *options) {
        if (!entry.is_object()) {
          continue;
        }
        const auto path = entry.find("path");
        const auto type = entry.find("type");
        if (path == entry.end() || !path->is_string() || type == entry.end() || !type->is_string()) {
          continue;
        }

        Option option;
        option.path = path->get<std::string>();
        if (option.path.empty()) {
          continue;
        }
        option.kind = kindFromType(type->get<std::string>());
        if (const auto format = entry.find("format"); format != entry.end() && format->is_string()) {
          option.format = format->get<std::string>();
        }
        if (const auto minimum = entry.find("min"); minimum != entry.end() && minimum->is_number()) {
          option.min = minimum->get<double>();
        }
        if (const auto maximum = entry.find("max"); maximum != entry.end() && maximum->is_number()) {
          option.max = maximum->get<double>();
        }
        if (const auto values = entry.find("values"); values != entry.end() && values->is_array()) {
          for (const nlohmann::json& value : *values) {
            if (value.is_string()) {
              option.values.push_back(value.get<std::string>());
            }
          }
        }
        if (const auto defaultValue = entry.find("default"); defaultValue != entry.end()) {
          option.hasDefault = true;
          option.defaultValue = *defaultValue;
        }

        result.catalog.byPath.emplace(option.path, result.catalog.options.size());
        result.catalog.options.push_back(std::move(option));
      }
    } catch (const nlohmann::json::exception& error) {
      result.error = std::string("could not parse schema: ") + error.what();
    }
    return result;
  }

  Result load() {
    Result result;
    const command::Result commandResult =
        command::run({"umbriel", "config", "schema", "--json"}, std::chrono::seconds(15));
    if (!commandResult.ok()) {
      result.error = trim(commandResult.err);
      if (result.error.empty()) {
        result.error = trim(commandResult.out);
      }
      if (result.error.empty()) {
        result.error = "could not read the Umbriel schema";
      }
      return result;
    }
    if (commandResult.out.empty()) {
      result.error = "Umbriel returned an empty schema";
      return result;
    }
    result = parse(commandResult.out);
    if (!result.error.empty()) {
      result.error = "Could not parse the Umbriel schema: " + result.error;
    }
    return result;
  }

} // namespace schema
