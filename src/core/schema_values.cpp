#include "core/schema_values.h"

#include "core/command.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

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

  void flattenInto(
      const nlohmann::json& value, std::string_view prefix,
      std::unordered_map<std::string, nlohmann::json>& output
  ) {
    if (value.is_object()) {
      for (auto it = value.begin(); it != value.end(); ++it) {
        const std::string path = prefix.empty() ? it.key() : std::string(prefix) + "." + it.key();
        flattenInto(it.value(), path, output);
      }
      return;
    }
    if (value.is_null() || prefix.empty()) {
      return;
    }
    output[std::string(prefix)] = value;
  }

} // namespace

namespace schema_values {

  std::string_view originName(Origin origin) {
    switch (origin) {
    case Origin::Managed:
      return "Managed";
    case Origin::PendingReset:
      return "Pending reset";
    case Origin::Inherited:
      return "Inherited";
    case Origin::Default:
      return "Default";
    case Origin::Unset:
      return "Unset";
    case Origin::NotActive:
      return "Not active";
    }
    return "Unknown";
  }

  std::unordered_map<std::string, nlohmann::json>
  flattenJson(const nlohmann::json& value, std::string_view prefix) {
    std::unordered_map<std::string, nlohmann::json> output;
    flattenInto(value, prefix, output);
    return output;
  }

  Snapshot loadSection(std::string_view section) {
    Snapshot snapshot;
    snapshot.section = std::string(section);

    const command::Result result = command::run(
        {"umbriel", "config", "get", snapshot.section, "--json"}, std::chrono::seconds(10)
    );
    if (!result.ok()) {
      snapshot.error = trim(result.err);
      if (snapshot.error.empty()) {
        snapshot.error = trim(result.out);
      }
      if (snapshot.error.empty()) {
        snapshot.error = "could not read the " + snapshot.section + " configuration";
      }
      return snapshot;
    }

    try {
      const nlohmann::json document = nlohmann::json::parse(result.out);
      const auto value = document.find("value");
      if (value == document.end() || !value->is_object()) {
        snapshot.error = "Umbriel returned an unexpected configuration document";
        return snapshot;
      }
      snapshot.values = flattenJson(*value, snapshot.section);
    } catch (const nlohmann::json::exception& error) {
      snapshot.error = std::string("could not parse configuration: ") + error.what();
    }
    return snapshot;
  }

  bool isMissingSectionError(std::string_view section, std::string_view error) {
    const std::string expected = "error: unknown config key: " + std::string(section);
    return error == std::string_view(expected);
  }

  Snapshot loadOptionalSection(std::string_view section) {
    Snapshot snapshot = loadSection(section);
    if (!snapshot.ok() && isMissingSectionError(section, snapshot.error)) {
      snapshot.error.clear();
    }
    return snapshot;
  }

  nlohmann::json tomlToJson(const toml::node& node) {
    if (node.is_boolean()) {
      return node.value<bool>().value_or(false);
    }
    if (node.is_integer()) {
      if (const auto value = node.value<std::int64_t>(); value.has_value()) {
        return *value;
      }
    }
    if (node.is_floating_point()) {
      return node.value<double>().value_or(0.0);
    }
    if (node.is_string()) {
      return node.value<std::string>().value_or("");
    }
    if (node.is_array()) {
      nlohmann::json array = nlohmann::json::array();
      for (const toml::node& element : *node.as_array()) {
        array.push_back(tomlToJson(element));
      }
      return array;
    }
    if (node.is_table()) {
      nlohmann::json object = nlohmann::json::object();
      for (const auto& [key, child] : *node.as_table()) {
        object[key.str()] = tomlToJson(child);
      }
      return object;
    }
    return nullptr;
  }

  Resolution resolveOrigin(
      const schema::Option& option, const std::optional<nlohmann::json>& storeValue,
      const std::optional<nlohmann::json>& baselineValue,
      const std::unordered_map<std::string, nlohmann::json>& effective
  ) {
    const auto effectiveValue = effective.find(option.path);
    const bool effectiveExists = effectiveValue != effective.end();
    const bool shadowed = baselineValue.has_value() && effectiveExists
        && effectiveValue->second != *baselineValue;
    const bool staged = storeValue.has_value()
        && (!baselineValue.has_value() || *storeValue != *baselineValue);

    if (shadowed && storeValue.has_value()) {
      return {
          .origin = Origin::NotActive,
          .value = *storeValue,
          .hasValue = true,
          .staged = staged,
      };
    }
    if (storeValue.has_value()) {
      return {
          .origin = Origin::Managed,
          .value = *storeValue,
          .hasValue = true,
          .staged = staged,
      };
    }
    if (baselineValue.has_value()) {
      if (effectiveExists) {
        return {
            .origin = Origin::PendingReset,
            .value = effectiveValue->second,
            .hasValue = true,
        };
      }
      if (option.hasDefault) {
        return {
            .origin = Origin::PendingReset,
            .value = option.defaultValue,
            .hasValue = true,
        };
      }
      return {
          .origin = Origin::PendingReset,
          .value = nullptr,
          .hasValue = false,
      };
    }
    if (effectiveExists) {
      const bool isDefault = option.hasDefault && effectiveValue->second == option.defaultValue;
      return {
          .origin = isDefault ? Origin::Default : Origin::Inherited,
          .value = effectiveValue->second,
          .hasValue = true,
      };
    }
    if (option.hasDefault) {
      return {
          .origin = Origin::Default,
          .value = option.defaultValue,
          .hasValue = true,
      };
    }
    return {};
  }

  std::unordered_map<std::string, nlohmann::json>
  captureManagedValues(
      const settings::Store& store, const schema::Catalog& catalog, std::string_view prefix
  ) {
    std::unordered_map<std::string, nlohmann::json> values;
    for (const schema::Option* option : catalog.leaves(prefix)) {
      if (const toml::node* node = store.get(option->path); node != nullptr) {
        values.emplace(option->path, tomlToJson(*node));
      }
    }
    return values;
  }

  std::size_t resetAppearance(settings::Store& store, const schema::Catalog& catalog) {
    std::size_t removed = 0;
    for (const schema::Option* option : catalog.leaves("appearance")) {
      if (store.remove(option->path)) {
        ++removed;
      }
    }
    return removed;
  }

  std::size_t resetInput(settings::Store& store, const schema::Catalog& catalog) {
    std::size_t removed = 0;
    for (const schema::Option* option : catalog.leaves("input")) {
      if (option->path == "input.cursor.theme" || option->path == "input.cursor.size"
          || option->path == "input.device" || option->path.starts_with("input.device.")) {
        continue;
      }
      if (store.remove(option->path)) {
        ++removed;
      }
    }
    return removed;
  }

  std::size_t resetLayout(
      settings::Store& store, const schema::Catalog& catalog, const std::vector<std::string>& outputNames
  ) {
    std::size_t removed = 0;
    for (const std::string_view prefix : {"layout", "workspaces", "overview"}) {
      for (const schema::Option* option : catalog.leaves(prefix)) {
        if (store.remove(option->path)) {
          ++removed;
        }
      }
    }
    if (store.remove("workspace")) {
      ++removed;
    }
    for (const std::string& output : outputNames) {
      const std::string base = "output." + output;
      if (store.remove(base + ".layout")) {
        ++removed;
      }
      if (store.remove(base + ".workspace_axis")) {
        ++removed;
      }
      if (store.remove(base + ".cyclic_workspaces")) {
        ++removed;
      }
    }
    return removed;
  }

  std::size_t resetHotCorners(settings::Store& store, const schema::Catalog& catalog) {
    std::size_t removed = 0;
    for (const schema::Option* option : catalog.leaves("hot_corners")) {
      if (store.remove(option->path)) {
        ++removed;
      }
    }
    return removed;
  }

  std::size_t resetAutostart(settings::Store& store) {
    return store.remove("general.autostart") ? 1 : 0;
  }

} // namespace schema_values
