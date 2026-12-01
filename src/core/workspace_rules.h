#pragma once

#include "core/settings_store.h"

#include <nlohmann/json.hpp>
#include <toml++/toml.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace workspace_rules {

  struct State {
    std::vector<nlohmann::json> effective;
    std::vector<nlohmann::json> managed;
    std::vector<nlohmann::json> savedManaged;
    std::string error;

    [[nodiscard]] bool ok() const noexcept { return error.empty(); }
  };

  [[nodiscard]] State parseEffective(std::string_view json);
  [[nodiscard]] State load(const settings::Store& store);

  [[nodiscard]] std::string selectorKey(const nlohmann::json& rule);
  [[nodiscard]] bool isManaged(const State& state, const nlohmann::json& effectiveRule);
  [[nodiscard]] bool isSavedManaged(const State& state, const nlohmann::json& effectiveRule);
  [[nodiscard]] std::vector<std::string> validationSelectorKeys(const State& state);

  [[nodiscard]] toml::table jsonToToml(const nlohmann::json& value);
  [[nodiscard]] std::vector<toml::table> toTomlTables(const std::vector<nlohmann::json>& rules);

  [[nodiscard]] std::optional<std::string> validateSelector(
      const nlohmann::json& draft, const std::vector<std::string>& existingKeys,
      std::string_view editingKey
  );

  void setManagedRules(settings::Store& store, const std::vector<nlohmann::json>& rules);

} // namespace workspace_rules
