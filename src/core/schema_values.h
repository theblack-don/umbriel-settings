#pragma once

#include "core/schema.h"
#include "core/settings_store.h"

#include <nlohmann/json.hpp>
#include <toml++/toml.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace schema_values {

  struct Snapshot {
    std::string section;
    std::unordered_map<std::string, nlohmann::json> values;
    std::string error;

    [[nodiscard]] bool ok() const noexcept { return error.empty(); }
  };

  enum class Origin {
    Managed,
    PendingReset,
    Inherited,
    Default,
    Unset,
    NotActive,
  };

  struct Resolution {
    Origin origin = Origin::Unset;
    nlohmann::json value;
    bool hasValue = false;
    bool staged = false;
  };

  [[nodiscard]] std::string_view originName(Origin origin);

  [[nodiscard]] std::unordered_map<std::string, nlohmann::json>
  flattenJson(const nlohmann::json& value, std::string_view prefix = {});

  [[nodiscard]] Snapshot loadSection(std::string_view section);
  [[nodiscard]] bool isMissingSectionError(std::string_view section, std::string_view error);
  // Returns an empty successful snapshot when Umbriel omits an absent section.
  [[nodiscard]] Snapshot loadOptionalSection(std::string_view section);
  [[nodiscard]] nlohmann::json tomlToJson(const toml::node& node);

  [[nodiscard]] Resolution resolveOrigin(
      const schema::Option& option, const std::optional<nlohmann::json>& storeValue,
      const std::optional<nlohmann::json>& baselineValue,
      const std::unordered_map<std::string, nlohmann::json>& effective
  );

  [[nodiscard]] std::unordered_map<std::string, nlohmann::json>
  captureManagedValues(const settings::Store& store, const schema::Catalog& catalog,
                       std::string_view prefix);

  // Removes all appearance.* schema leaves from the managed store; colors are untouched.
  std::size_t resetAppearance(settings::Store& store, const schema::Catalog& catalog);

  // Removes Input leaves while preserving cursor theme/size and per-device rules.
  std::size_t resetInput(settings::Store& store, const schema::Catalog& catalog);

  // Removes layout/workspaces/overview, managed workspace rules, and per-output layout keys.
  std::size_t resetLayout(
      settings::Store& store, const schema::Catalog& catalog, const std::vector<std::string>& outputNames
  );

  // Removes all hot_corners.* schema leaves.
  std::size_t resetHotCorners(settings::Store& store, const schema::Catalog& catalog);

  // Removes the managed general.autostart override.
  std::size_t resetAutostart(settings::Store& store);

} // namespace schema_values
