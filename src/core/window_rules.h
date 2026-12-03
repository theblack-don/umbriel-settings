#pragma once

#include "core/schema.h"
#include "core/schema_meta.h"
#include "core/settings_store.h"

#include <nlohmann/json.hpp>
#include <toml++/toml.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace window_rules {

  struct State {
    std::vector<nlohmann::json> effective;
    std::vector<nlohmann::json> managed;
    std::vector<nlohmann::json> savedManaged;
    std::string error;

    [[nodiscard]] bool ok() const noexcept { return error.empty(); }
  };

  enum class Origin {
    Managed,
    SavedManaged,
    Inherited,
  };

  struct Classification {
    std::vector<Origin> origins;
    std::size_t inheritedCount = 0;
  };

  struct WindowInfo {
    std::string id;
    std::string appId;
    std::string title;
    std::string xdgTag;
    std::string contentType;
    bool floating = false;
    bool focused = false;
    bool fullscreen = false;
    bool maximized = false;
    bool maximizedToEdges = false;
    bool pinned = false;
    std::string parent;
    std::string output;
    std::string workspace;
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    int pid = 0;
    bool visible = true;
    bool xwayland = false;
  };

  struct WindowList {
    std::vector<WindowInfo> windows;
    std::string error;

    [[nodiscard]] bool ok() const noexcept { return error.empty(); }
  };

  struct UsableArea {
    int width = 0;
    int height = 0;
    int x = 0;
    int y = 0;
  };

  struct CaptureOptions {
    bool appId = true;
    bool size = true;
    bool title = false;
    bool tag = false;
    bool contentType = false;
    bool position = false;
    bool output = false;
    bool dialog = false;
    bool forceFloating = false;
  };

  struct GeometryKeys {
    std::string pixelTable;
    std::string fractionTable;
    std::string sizeArray;
    std::string widthScalar;
    std::string heightScalar;
    std::string positionTable;
    bool scalarFraction = false;

    [[nodiscard]] bool hasSize() const noexcept {
      return !pixelTable.empty() || !fractionTable.empty() || !sizeArray.empty()
          || (!widthScalar.empty() && !heightScalar.empty());
    }
    [[nodiscard]] bool hasPosition() const noexcept { return !positionTable.empty(); }
  };

  struct RuleField {
    std::string path;
    std::string key;
    std::string group;
    schema::Option option;
    schema_meta::FieldMeta meta;
  };

  [[nodiscard]] State parseEffective(std::string_view json);
  [[nodiscard]] State load(const settings::Store& store);
  [[nodiscard]] Classification classifyEffective(const State& state);

  [[nodiscard]] std::string fingerprint(const nlohmann::json& rule);
  [[nodiscard]] bool hasSelectors(const nlohmann::json& rule);
  [[nodiscard]] std::string ruleSummary(const nlohmann::json& rule);

  [[nodiscard]] std::string regexEscape(std::string_view value);
  [[nodiscard]] std::string exactRegex(std::string_view value);
  [[nodiscard]] std::optional<std::string> validatePatterns(const nlohmann::json& rule);
  [[nodiscard]] std::optional<std::string> validateRule(
      const nlohmann::json& rule, const schema::Catalog& catalog
  );
  void pruneEmpty(nlohmann::json& rule);

  [[nodiscard]] std::vector<RuleField> fieldCatalog(const schema::Catalog& catalog);
  [[nodiscard]] GeometryKeys geometryKeys(const schema::Catalog& catalog);

  [[nodiscard]] WindowList parseWindowList(std::string_view json);
  [[nodiscard]] WindowList listWindows();
  [[nodiscard]] std::unordered_map<std::string, UsableArea> parseUsableAreas(std::string_view text);
  [[nodiscard]] std::unordered_map<std::string, UsableArea> listUsableAreas();
  [[nodiscard]] nlohmann::json detectRule(
      const WindowInfo& window, const std::optional<UsableArea>& usableArea,
      const schema::Catalog& catalog, const CaptureOptions& options
  );

  [[nodiscard]] toml::table jsonToToml(const nlohmann::json& value);
  [[nodiscard]] std::vector<toml::table> toTomlTables(const std::vector<nlohmann::json>& rules);

  void setManagedRules(settings::Store& store, const std::vector<nlohmann::json>& rules);

} // namespace window_rules
