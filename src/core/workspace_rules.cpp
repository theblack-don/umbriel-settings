#include "core/workspace_rules.h"

#include "core/command.h"
#include "core/schema_values.h"

#include <algorithm>
#include <chrono>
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

  void appendJson(toml::array& array, const nlohmann::json& value);

  void insertJson(toml::table& table, const std::string& key, const nlohmann::json& value) {
    if (value.is_object()) {
      table.insert(key, workspace_rules::jsonToToml(value));
    } else if (value.is_array()) {
      toml::array array;
      for (const nlohmann::json& item : value) {
        appendJson(array, item);
      }
      table.insert(key, std::move(array));
    } else if (value.is_boolean()) {
      table.insert(key, value.get<bool>());
    } else if (value.is_number_integer()) {
      table.insert(key, value.get<std::int64_t>());
    } else if (value.is_number()) {
      table.insert(key, value.get<double>());
    } else if (value.is_string()) {
      table.insert(key, value.get<std::string>());
    }
  }

  void appendJson(toml::array& array, const nlohmann::json& value) {
    if (value.is_object()) {
      array.push_back(workspace_rules::jsonToToml(value));
    } else if (value.is_array()) {
      toml::array nested;
      for (const nlohmann::json& item : value) {
        appendJson(nested, item);
      }
      array.push_back(std::move(nested));
    } else if (value.is_boolean()) {
      array.push_back(value.get<bool>());
    } else if (value.is_number_integer()) {
      array.push_back(value.get<std::int64_t>());
    } else if (value.is_number()) {
      array.push_back(value.get<double>());
    } else if (value.is_string()) {
      array.push_back(value.get<std::string>());
    }
  }

} // namespace

namespace workspace_rules {

  State parseEffective(std::string_view json) {
    State state;
    try {
      const nlohmann::json document = nlohmann::json::parse(json);
      const nlohmann::json* value = &document;
      if (document.is_object()) {
        const auto found = document.find("value");
        if (found == document.end()) {
          state.error = "workspace configuration does not contain a value array";
          return state;
        }
        value = &*found;
      }
      if (!value->is_array()) {
        state.error = "workspace configuration value is not an array";
        return state;
      }
      for (const nlohmann::json& entry : *value) {
        if (entry.is_object()) {
          state.effective.push_back(entry);
        }
      }
    } catch (const nlohmann::json::exception& error) {
      state.error = std::string("could not parse workspace rules: ") + error.what();
    }
    return state;
  }

  State load(const settings::Store& store) {
    State state;
    const auto readRules = [](const settings::Store& source, std::vector<nlohmann::json>& output) {
      if (const toml::array* array = source.getArray("workspace")) {
        for (const toml::node& entry : *array) {
          if (entry.is_table()) {
            output.push_back(schema_values::tomlToJson(entry));
          }
        }
      }
    };
    readRules(store, state.managed);

    if (!store.path().empty()) {
      settings::Store saved(store.path());
      if (saved.load()) {
        readRules(saved, state.savedManaged);
      }
    }

    const command::Result result =
        command::run({"umbriel", "config", "get", "workspace", "--json"}, std::chrono::seconds(10));
    if (!result.ok()) {
      state.error = trim(result.err);
      if (state.error.empty()) {
        state.error = trim(result.out);
      }
      if (state.error.empty()) {
        state.error = "could not read the effective workspace rules";
      }
      if (schema_values::isMissingSectionError("workspace", state.error)) {
        state.error.clear();
      }
      return state;
    }

    State effective = parseEffective(result.out);
    state.effective = std::move(effective.effective);
    state.error = std::move(effective.error);
    return state;
  }

  std::string selectorKey(const nlohmann::json& rule) {
    if (!rule.is_object()) {
      return {};
    }
    std::string output = "*";
    if (const auto found = rule.find("output"); found != rule.end() && found->is_string()) {
      const std::string value = found->get<std::string>();
      if (!value.empty()) {
        output = value;
      }
    }

    if (const auto index = rule.find("index");
        index != rule.end() && index->is_number_integer()) {
      return "index:" + output + ":" + std::to_string(index->get<std::int64_t>());
    }
    if (const auto name = rule.find("name");
        name != rule.end() && name->is_string() && !name->get<std::string>().empty()) {
      return "name:" + output + ":" + name->get<std::string>();
    }
    return {};
  }

  bool isManaged(const State& state, const nlohmann::json& effectiveRule) {
    const std::string key = selectorKey(effectiveRule);
    if (key.empty()) {
      return false;
    }
    return std::ranges::any_of(state.managed, [&key](const nlohmann::json& rule) {
      return selectorKey(rule) == key;
    });
  }

  bool isSavedManaged(const State& state, const nlohmann::json& effectiveRule) {
    const std::string key = selectorKey(effectiveRule);
    if (key.empty()) {
      return false;
    }
    return std::ranges::any_of(state.savedManaged, [&key](const nlohmann::json& rule) {
      return selectorKey(rule) == key;
    });
  }

  std::vector<std::string> validationSelectorKeys(const State& state) {
    std::vector<std::string> keys;
    const auto add = [&keys](const std::string& key) {
      if (!key.empty() && std::ranges::find(keys, key) == keys.end()) {
        keys.push_back(key);
      }
    };
    for (const nlohmann::json& rule : state.effective) {
      if (!isSavedManaged(state, rule)) {
        add(selectorKey(rule));
      }
    }
    for (const nlohmann::json& rule : state.managed) {
      add(selectorKey(rule));
    }
    return keys;
  }

  toml::table jsonToToml(const nlohmann::json& value) {
    toml::table table;
    if (!value.is_object()) {
      return table;
    }
    for (auto it = value.begin(); it != value.end(); ++it) {
      insertJson(table, it.key(), it.value());
    }
    return table;
  }

  std::vector<toml::table> toTomlTables(const std::vector<nlohmann::json>& rules) {
    std::vector<toml::table> tables;
    tables.reserve(rules.size());
    for (const nlohmann::json& rule : rules) {
      if (rule.is_object()) {
        tables.push_back(jsonToToml(rule));
      }
    }
    return tables;
  }

  std::optional<std::string> validateSelector(
      const nlohmann::json& draft, const std::vector<std::string>& existingKeys,
      std::string_view editingKey
  ) {
    if (!draft.is_object()) {
      return "Workspace rule is not a valid object.";
    }

    const auto index = draft.find("index");
    const bool hasIndex = index != draft.end() && !index->is_null();
    if (hasIndex) {
      if (!index->is_number_integer()) {
        return "Workspace index must be a whole number between 1 and 64.";
      }
      const std::int64_t value = index->get<std::int64_t>();
      if (value < 1 || value > 64) {
        return "Workspace index must be between 1 and 64.";
      }
    } else {
      const auto name = draft.find("name");
      const bool hasName = name != draft.end() && name->is_string() && !trim(name->get<std::string>()).empty();
      if (!hasName) {
        return "Set a workspace index between 1 and 64 or a non-empty name.";
      }
    }

    const std::string key = selectorKey(draft);
    if (key.empty()) {
      return "Workspace rule needs an index or name.";
    }
    for (const std::string& existing : existingKeys) {
      if (existing != editingKey && existing == key) {
        return "A workspace rule with this selector already exists.";
      }
    }
    return std::nullopt;
  }

  void setManagedRules(settings::Store& store, const std::vector<nlohmann::json>& rules) {
    store.setTableArray("workspace", toTomlTables(rules));
  }

} // namespace workspace_rules
