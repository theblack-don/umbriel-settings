#include "core/command.h"
#include "core/apply.h"
#include "core/schema.h"
#include "core/schema_meta.h"
#include "core/schema_values.h"
#include "core/settings_store.h"
#include "core/window_rules.h"
#include "core/workspace_rules.h"
#include "core/workspaces.h"

#include <nlohmann/json.hpp>
#include <toml++/toml.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
#include <unistd.h>

namespace {

  int g_failures = 0;

  void expect(bool condition, std::string_view message) {
    if (!condition) {
      std::cerr << "FAIL: " << message << '\n';
      ++g_failures;
    }
  }

  constexpr std::string_view kSchema = R"({
    "version": "0.1.0",
    "revision": "fixture",
    "options": [
      {"path": "appearance", "type": "table"},
      {"path": "appearance.enabled", "type": "bool", "default": false},
      {"path": "appearance.count", "type": "int", "min": -1, "max": 10, "default": 0},
      {"path": "appearance.ratio", "type": "float", "min": 0.0, "max": 1.0, "default": 0.0},
      {"path": "appearance.name", "type": "string", "default": ""},
      {"path": "appearance.mode", "type": "enum", "values": ["a", "b"], "default": "a"},
      {"path": "appearance.color", "type": "color", "default": "#fff"},
      {"path": "appearance.strings", "type": "string_array", "default": []},
      {"path": "appearance.ints", "type": "int_array", "default": [1, 2]},
      {"path": "appearance.floats", "type": "float_array", "default": [1.5]},
      {"path": "appearance.int_or_string", "type": "int_or_string"},
      {"path": "appearance.int_or_string_array", "type": "int_or_string_array"},
      {"path": "appearance.string_or_string_array", "type": "string_or_string_array"},
      {"path": "appearance.float_or_table", "type": "float_or_table"},
      {"path": "appearance.string_or_table", "type": "string_or_table"},
      {"path": "appearance.map", "type": "map"},
      {"path": "appearance.rules", "type": "array_of_tables"},
      {"path": "appearance.enum_or_array", "type": "enum_or_array", "values": ["a", "b"], "default": []},
      {"path": "appearance.unknown", "type": "future_type"},
      {"path": "animation.beziers.<name>", "type": "float_array"},
      {"path": "window_rule[].match.name", "type": "string"},
      {"path": "appearance.zeta", "type": "int", "default": 1},
      {"path": "input", "type": "table"},
      {"path": "input.keyboard.repeat_rate", "type": "int", "min": 0, "max": 1000, "default": 25},
      {"path": "input.keyboard.layout", "type": "string"},
      {"path": "input.touchpad.tap", "type": "bool", "default": true},
      {"path": "input.touchpad.scroll_factor", "type": "float_or_table", "min": 0.1, "max": 10.0},
      {"path": "input.touchpad.scroll_factor.horizontal", "type": "float", "min": 0.1, "max": 10.0},
      {"path": "input.touchpad.scroll_factor.vertical", "type": "float", "min": 0.1, "max": 10.0},
      {"path": "input.cursor.theme", "type": "string"},
      {"path": "input.cursor.size", "type": "int", "min": 1, "max": 512, "default": 24},
      {"path": "input.tablet.calibration_matrix", "type": "float_array"},
      {"path": "input.device", "type": "array_of_tables"},
      {"path": "layout", "type": "table"},
      {"path": "layout.mode", "type": "enum", "values": ["scrolling", "dwindle", "master", "stacking"],
       "default": "scrolling"},
      {"path": "layout.gap", "type": "int", "min": 0, "max": 500, "default": 8},
      {"path": "workspaces", "type": "table"},
      {"path": "workspaces.back_and_forth", "type": "bool", "default": false},
      {"path": "overview", "type": "table"},
      {"path": "overview.zoom", "type": "float", "min": 0.1, "max": 0.75, "default": 0.5},
      {"path": "output.<name>.layout", "type": "table"},
      {"path": "output.<name>.layout.mode", "type": "enum",
       "values": ["scrolling", "dwindle", "master", "stacking"]},
      {"path": "output.<name>.layout.scrolling.default_extent_fraction", "type": "float", "min": 0.1,
       "max": 4.0},
      {"path": "output.<name>.workspace_axis", "type": "enum", "values": ["vertical", "horizontal"],
       "default": "vertical"},
      {"path": "output.<name>.cyclic_workspaces", "type": "bool", "default": false},
      {"path": "hot_corners", "type": "table"},
      {"path": "hot_corners.top_left.enabled", "type": "bool", "default": false},
      {"path": "hot_corners.top_left.delay_ms", "type": "int", "min": 0, "max": 10000, "default": 500},
      {"path": "hot_corners.top_left.action", "type": "string", "format": "action"}
    ]
  })";

  constexpr std::string_view kWindowRuleLegacySchema = R"({
    "version": "0.1.0",
    "revision": "legacy-window-rules",
    "options": [
      {"path": "window_rule", "type": "array_of_tables"},
      {"path": "window_rule[].match", "type": "table"},
      {"path": "window_rule[].match.app_id", "type": "string_or_string_array", "format": "regex"},
      {"path": "window_rule[].match.title", "type": "string_or_string_array", "format": "regex"},
      {"path": "window_rule[].match.xdg_tag", "type": "string_or_string_array", "format": "regex"},
      {"path": "window_rule[].match.content_type", "type": "enum",
       "values": ["none", "photo", "video", "game"]},
      {"path": "window_rule[].match.output", "type": "string_or_string_array", "format": "regex"},
      {"path": "window_rule[].match.is_dialog", "type": "bool"},
      {"path": "window_rule[].match.is_focused", "type": "bool"},
      {"path": "window_rule[].match.is_floating", "type": "bool"},
      {"path": "window_rule[].match.layout", "type": "enum_or_array",
       "values": ["scrolling", "dwindle", "master", "stacking"]},
      {"path": "window_rule[].default_floating", "type": "bool"},
      {"path": "window_rule[].default_floating_size_px", "type": "table"},
      {"path": "window_rule[].default_floating_size_px.width", "type": "int", "min": 1, "max": 100000},
      {"path": "window_rule[].default_floating_size_px.height", "type": "int", "min": 1, "max": 100000},
      {"path": "window_rule[].default_position", "type": "table"},
      {"path": "window_rule[].default_position.x", "type": "int", "min": -100000, "max": 100000},
      {"path": "window_rule[].default_position.y", "type": "int", "min": -100000, "max": 100000},
      {"path": "window_rule[].default_position.anchor", "type": "enum",
       "values": ["top_left", "center"]},
      {"path": "window_rule[].default_workspace", "type": "int_or_string", "min": 1, "max": 64},
      {"path": "window_rule[].opacity", "type": "float", "min": 0.0, "max": 1.0},
      {"path": "window_rule[].border_width", "type": "int", "min": 0, "max": 100},
      {"path": "window_rule[].border_color_focused", "type": "color"},
      {"path": "window_rule[].blur", "type": "bool"},
      {"path": "window_rule[].title_bar_buttons", "type": "string_array"}
    ]
  })";

  constexpr std::string_view kWindowRuleModernSchema = R"({
    "version": "0.2.0",
    "revision": "modern-window-rules",
    "options": [
      {"path": "window_rule", "type": "array_of_tables"},
      {"path": "window_rule[].match", "type": "table"},
      {"path": "window_rule[].match.app_id", "type": "string_or_string_array", "format": "regex"},
      {"path": "window_rule[].match.title", "type": "string_or_string_array", "format": "regex"},
      {"path": "window_rule[].default_floating", "type": "bool"},
      {"path": "window_rule[].default_size", "type": "int_array"},
      {"path": "window_rule[].default_position", "type": "table"},
      {"path": "window_rule[].default_position.x", "type": "int"},
      {"path": "window_rule[].default_position.y", "type": "int"}
    ]
  })";

  constexpr std::string_view kWindowRuleFractionSchema = R"({
    "version": "0.3.0",
    "revision": "fraction-window-rules",
    "options": [
      {"path": "window_rule", "type": "array_of_tables"},
      {"path": "window_rule[].match", "type": "table"},
      {"path": "window_rule[].match.app_id", "type": "string_or_string_array", "format": "regex"},
      {"path": "window_rule[].default_floating", "type": "bool"},
      {"path": "window_rule[].default_floating_size", "type": "table"},
      {"path": "window_rule[].default_floating_size.width", "type": "float", "min": 0.1, "max": 1.0},
      {"path": "window_rule[].default_floating_size.height", "type": "float", "min": 0.1, "max": 1.0},
      {"path": "window_rule[].default_position", "type": "table"},
      {"path": "window_rule[].default_position.x", "type": "int"},
      {"path": "window_rule[].default_position.y", "type": "int"}
    ]
  })";

  void testSchemaParse() {
    const schema::Result result = schema::parse(kSchema);
    expect(result.ok(), "fixture schema parses");
    expect(result.catalog.version == "0.1.0", "schema version");
    expect(result.catalog.revision == "fixture", "schema revision");

    const schema::Option* enabled = result.catalog.find("appearance.enabled");
    expect(enabled != nullptr && enabled->kind == schema::Kind::Bool, "bool kind");
    expect(enabled != nullptr && enabled->hasDefault && !enabled->defaultValue.get<bool>(), "false default is present");

    const schema::Option* count = result.catalog.find("appearance.count");
    expect(count != nullptr && count->kind == schema::Kind::Int, "int kind");
    expect(count != nullptr && count->hasDefault && count->defaultValue.get<int>() == 0, "zero default is present");
    expect(count != nullptr && count->min.value_or(0.0) == -1.0 && count->max.value_or(0.0) == 10.0, "int range");

    const schema::Option* ratio = result.catalog.find("appearance.ratio");
    expect(ratio != nullptr && ratio->kind == schema::Kind::Float, "float kind");
    expect(ratio != nullptr && ratio->min.value_or(1.0) == 0.0 && ratio->max.value_or(0.0) == 1.0, "float range");

    const schema::Option* mode = result.catalog.find("appearance.mode");
    expect(mode != nullptr && mode->kind == schema::Kind::Enum, "enum kind");
    expect(mode != nullptr && mode->values == std::vector<std::string>{"a", "b"}, "enum values");

    const schema::Option* strings = result.catalog.find("appearance.strings");
    expect(
        strings != nullptr && strings->hasDefault && strings->defaultValue.is_array() && strings->defaultValue.empty(),
        "empty array default is present"
    );
    expect(
        result.catalog.find("appearance.enum_or_array")->kind == schema::Kind::EnumOrArray,
        "enum or array kind"
    );
    expect(
        result.catalog.find("appearance.unknown")->kind == schema::Kind::Unknown, "unknown kind"
    );
    expect(schema::isContainer(schema::Kind::Table), "table is a container");
    expect(schema::isContainer(schema::Kind::Map), "map is a container");
    expect(schema::isContainer(schema::Kind::ArrayOfTables), "array of tables is a container");
    expect(!schema::isContainer(schema::Kind::FloatOrTable), "float-or-table is a leaf");

    const std::vector<const schema::Option*> leaves = result.catalog.leaves("appearance");
    expect(leaves.size() == 17, "appearance fixture leaf count");
    expect(leaves.front()->path == "appearance.enabled", "leaf ordering starts at first option");
    expect(leaves.back()->path == "appearance.zeta", "leaf ordering preserves schema order");
    expect(
        std::ranges::none_of(leaves, [](const schema::Option* option) {
          return option->path == "appearance"
              || option->path == "appearance.map"
              || option->path == "appearance.rules";
        }),
        "containers are excluded from leaves"
    );
    expect(
        std::ranges::none_of(result.catalog.leaves(), [](const schema::Option* option) {
          return schema::isPlaceholderPath(option->path);
        }),
        "placeholder paths are excluded from leaves"
    );
    expect(result.catalog.leaves("appearance.count").size() == 1, "prefix lookup matches an exact leaf");
  }

  void testFlattenJson() {
    const nlohmann::json value = {
        {"blur", {{"enabled", true}, {"radius", 5}}},
        {"array", {1, 2}},
        {"empty", nlohmann::json::array()},
        {"nil", nullptr},
        {"name", "x"},
    };
    const auto flattened = schema_values::flattenJson(value, "appearance");
    expect(flattened.at("appearance.blur.enabled") == true, "flatten nested object");
    expect(flattened.at("appearance.blur.radius") == 5, "flatten nested number");
    expect(flattened.at("appearance.array") == nlohmann::json::array({1, 2}), "flatten keeps arrays");
    expect(flattened.at("appearance.empty").is_array() && flattened.at("appearance.empty").empty(), "flatten keeps empty arrays");
    expect(flattened.find("appearance.nil") == flattened.end(), "flatten drops null");
    expect(flattened.at("appearance.name") == "x", "flatten scalar");
  }

  void testTomlToJson() {
    const toml::table document = toml::parse(R"(
      boolean = false
      integer = -3
      floating = 1.25
      text = "hello"
      strings = ["a", "b"]
      integers = [1, 2]
    )");
    expect(schema_values::tomlToJson(*document.get("boolean")) == false, "toml bool conversion");
    expect(schema_values::tomlToJson(*document.get("integer")) == -3, "toml int conversion");
    expect(schema_values::tomlToJson(*document.get("floating")) == 1.25, "toml float conversion");
    expect(schema_values::tomlToJson(*document.get("text")) == "hello", "toml string conversion");
    expect(
        schema_values::tomlToJson(*document.get("strings")) == nlohmann::json::array({"a", "b"}),
        "toml string array conversion"
    );
    expect(
        schema_values::tomlToJson(*document.get("integers")) == nlohmann::json::array({1, 2}),
        "toml int array conversion"
    );
  }

  void testStoreTableArray(const std::filesystem::path& root) {
    const std::filesystem::path path = root / "managed-table-array.toml";
    settings::Store store(path);
    std::string error;
    expect(store.load(&error), "table-array store loads");

    toml::table first;
    first.insert("index", 1);
    first.insert("output", "DP-1");
    toml::table layout;
    layout.insert("mode", "scrolling");
    first.insert("layout", std::move(layout));
    toml::table second;
    second.insert("name", "dev");

    store.setTableArray("workspace", {first, second});
    const toml::array* array = store.getArray("workspace");
    expect(array != nullptr && array->size() == 2, "table array has two entries");
    expect(store.serialize().find("[[workspace]]") != std::string::npos, "table array serializes as [[workspace]]");
    expect(store.save(&error), "table array saves");

    settings::Store reloaded(path);
    expect(reloaded.load(&error), "table-array store reloads");
    const toml::array* reloadedArray = reloaded.getArray("workspace");
    expect(reloadedArray != nullptr && reloadedArray->size() == 2, "table array round-trips");
    expect(reloaded.get("workspace")->is_array(), "workspace path is an array");

    reloaded.setTableArray("workspace", {});
    expect(!reloaded.contains("workspace"), "empty table array removes the path");
  }

  void testWorkspacesParse() {
    constexpr std::string_view fixture = R"([
      {"id":"DP-1:1","name":"1","output":"DP-1","index":1,"active":true,"focused":true,
       "occupied":true,"named":false,"layout":"scrolling","layout_override":false,"window_count":2},
      {"id":"DP-2:3","name":"dev","output":"DP-2","index":3,"active":false,"focused":false,
       "occupied":true,"named":true,"layout":"dwindle","layout_override":true,"window_count":1},
      {"id":"DP-2:4","name":"4","output":"DP-2","index":4,"active":false,"focused":false,
       "occupied":false,"named":false,"layout":"dwindle","layout_override":false,"window_count":0}
    ])";
    const workspaces::State state = workspaces::parse(fixture);
    expect(state.ok(), "workspace fixture parses");
    expect(state.workspaces.size() == 3, "workspace fixture count");
    if (state.workspaces.size() != 3) {
      return;
    }
    const workspaces::Workspace& first = state.workspaces[0];
    expect(first.id == "DP-1:1" && first.output == "DP-1", "workspace identity");
    expect(first.index == 1 && first.active && first.focused, "workspace index and state");
    expect(first.occupied && first.windowCount == 2, "workspace occupancy");
    expect(!first.named && !first.layoutOverride && first.layout == "scrolling", "workspace layout state");

    const workspaces::Workspace& second = state.workspaces[1];
    expect(second.name == "dev" && second.named, "named workspace");
    expect(second.layoutOverride && second.windowCount == 1, "workspace override and window count");

    const workspaces::Workspace& third = state.workspaces[2];
    expect(!third.occupied && third.windowCount == 0, "empty workspace");

    const workspaces::State bad = workspaces::parse("{}");
    expect(!bad.ok() && !bad.error.empty(), "workspace document must be an array");
  }

  void testWorkspaceRules(const std::filesystem::path& root) {
    using nlohmann::json;

    const json indexRule = {{"index", 3}, {"output", "DP-1"}};
    const json nameRule = {{"name", "dev"}, {"output", "DP-2"}};
    const json allIndexRule = {{"index", 2}};
    const json allNameRule = {{"name", "mail"}};
    expect(workspace_rules::selectorKey(indexRule) == "index:DP-1:3", "index selector key");
    expect(workspace_rules::selectorKey(nameRule) == "name:DP-2:dev", "name selector key");
    expect(workspace_rules::selectorKey(allIndexRule) == "index:*:2", "all-output index selector key");
    expect(workspace_rules::selectorKey(allNameRule) == "name:*:mail", "all-output name selector key");
    expect(workspace_rules::selectorKey(json::object()).empty(), "missing selector has an empty key");

    const workspace_rules::State parsed = workspace_rules::parseEffective(R"({
      "override": false,
      "value": [
        {"index": 1, "output": "DP-1", "layout": {"mode": "scrolling"}},
        {"name": "dev", "layout": {"gap": 12}}
      ]
    })");
    expect(parsed.ok() && parsed.effective.size() == 2, "effective workspace document parses");
    const workspace_rules::State arrayParsed = workspace_rules::parseEffective(
        R"([{"index": 4, "output": "DP-2"}])"
    );
    expect(arrayParsed.ok() && arrayParsed.effective.size() == 1, "raw workspace array parses");
    const workspace_rules::State badParsed = workspace_rules::parseEffective("{}");
    expect(!badParsed.ok() && !badParsed.error.empty(), "workspace document without a value array fails");

    workspace_rules::State classification;
    classification.effective = {
        {{"index", 1}, {"output", "DP-1"}},
        {{"index", 2}, {"output", "DP-1"}},
    };
    classification.managed = {
        {{"index", 1}, {"output", "DP-1"}, {"layout", {{"gap", 20}}}},
    };
    expect(workspace_rules::isManaged(classification, classification.effective[0]), "matching rule is managed");
    expect(!workspace_rules::isManaged(classification, classification.effective[1]), "other rule is inherited");

    const std::vector<std::string> existing{"index:DP-1:3", "name:*:dev"};
    expect(
        workspace_rules::validateSelector(indexRule, existing, "").has_value(),
        "duplicate index selector is rejected"
    );
    expect(
        !workspace_rules::validateSelector(indexRule, existing, "index:DP-1:3").has_value(),
        "editing the same selector is allowed"
    );
    expect(
        !workspace_rules::validateSelector({{"index", 3}, {"output", "DP-2"}}, existing, "").has_value(),
        "same index on another output is allowed"
    );
    expect(
        workspace_rules::validateSelector({{"name", "dev"}}, existing, "").has_value(),
        "duplicate name selector is rejected"
    );
    expect(
        workspace_rules::validateSelector({{"index", 0}}, existing, "").has_value(),
        "index below range is rejected"
    );
    expect(
        workspace_rules::validateSelector({{"index", 65}}, existing, "").has_value(),
        "index above range is rejected"
    );
    expect(
        workspace_rules::validateSelector({{"name", "   "}}, existing, "").has_value(),
        "blank name is rejected"
    );

    const json complexRule = {
        {"index", 2},
        {"output", "DP-1"},
        {"name", "dev"},
        {"layout",
         {
             {"mode", "master"},
             {"gap", 12},
             {"struts", {{"left", 450}, {"right", 450}, {"top", 0}, {"bottom", 0}}},
             {"master", {{"position", "right"}, {"default_width_fraction", 0.6}}},
             {"dwindle", {{"preserve_split", true}}},
             {"new_exits_fullscreen", {"tiled", "pinned"}},
         }},
    };
    const toml::table table = workspace_rules::jsonToToml(complexRule);
    expect(
        schema_values::tomlToJson(table) == complexRule,
        "workspace rule round-trips through TOML"
    );
    const std::vector<toml::table> tables = workspace_rules::toTomlTables({complexRule});
    expect(tables.size() == 1, "JSON rules convert to TOML tables");

    const std::filesystem::path path = root / "managed-rules.toml";
    settings::Store store(path);
    std::string error;
    expect(store.load(&error), "workspace-rule store loads");
    workspace_rules::setManagedRules(store, {indexRule, complexRule});
    const toml::array* array = store.getArray("workspace");
    expect(array != nullptr && array->size() == 2, "managed rules are stored as an array");
    workspace_rules::setManagedRules(store, {});
    expect(!store.contains("workspace"), "empty managed rules remove the workspace array");
  }

  void testWorkspaceRuleTruth() {
    using nlohmann::json;
    workspace_rules::State state;
    state.effective = {
        {{"index", 1}, {"output", "DP-1"}},
        {{"index", 2}, {"output", "DP-1"}},
        {{"index", 3}, {"output", "DP-1"}},
    };
    state.savedManaged = {
        {{"index", 1}, {"output", "DP-1"}},
        {{"index", 2}, {"output", "DP-1"}},
    };
    state.managed = {
        {{"index", 2}, {"output", "DP-1"}, {"layout", {{"gap", 20}}}},
        {{"index", 4}, {"output", "DP-1"}},
    };

    expect(workspace_rules::isSavedManaged(state, state.effective[0]), "saved-managed rule is recognized");
    expect(workspace_rules::isSavedManaged(state, state.effective[1]), "edited saved-managed rule is recognized");
    expect(!workspace_rules::isSavedManaged(state, state.effective[2]), "inherited rule is not saved-managed");

    const std::vector<std::string> keys = workspace_rules::validationSelectorKeys(state);
    expect(std::ranges::count(keys, "index:DP-1:1") == 0, "deleted saved-managed selector is re-addable");
    expect(std::ranges::count(keys, "index:DP-1:2") == 1, "current staged key is deduped");
    expect(std::ranges::count(keys, "index:DP-1:3") == 1, "inherited selector is retained");
    expect(std::ranges::count(keys, "index:DP-1:4") == 1, "staged new selector is retained");

    expect(
        workspace_rules::validateSelector(
            json{{"index", 1}, {"output", "DP-1"}}, keys, ""
        ).has_value() == false,
        "readding a deleted saved-managed selector is allowed"
    );
    expect(
        workspace_rules::validateSelector(
            json{{"index", 3}, {"output", "DP-1"}}, keys, ""
        ).has_value(),
        "genuine inherited duplicate is rejected"
    );
    expect(
        workspace_rules::validateSelector(
            json{{"index", 5}, {"output", "DP-1"}}, keys, "index:DP-1:2"
        ).has_value() == false,
        "editing a selector is not blocked by the old key"
    );
    expect(
        workspace_rules::validateSelector(
            json{{"index", 3}, {"output", "DP-1"}}, keys, "index:DP-1:2"
        ).has_value(),
        "editing cannot claim another selector"
    );
  }

  void testWindowRules(const std::filesystem::path& root) {
    using nlohmann::json;

    const window_rules::State parsed = window_rules::parseEffective(R"({
      "override": false,
      "value": [
        {"match": {"app_id": "^kitty$"}, "default_floating": true},
        {"opacity": 0.9}
      ]
    })");
    expect(parsed.ok() && parsed.effective.size() == 2, "effective window rule document parses");
    const window_rules::State arrayParsed = window_rules::parseEffective(
        R"([{"match": {"app_id": "^kitty$"}}])"
    );
    expect(arrayParsed.ok() && arrayParsed.effective.size() == 1, "raw window rule array parses");
    const window_rules::State mixedParsed =
        window_rules::parseEffective(R"([1, {"match": {"app_id": "^kitty$"}}, "text"])");
    expect(mixedParsed.ok() && mixedParsed.effective.size() == 1, "non-object window rule entries are skipped");
    const window_rules::State badParsed = window_rules::parseEffective("{");
    expect(!badParsed.ok() && !badParsed.error.empty(), "malformed window rule document fails");
    const window_rules::State missingValue = window_rules::parseEffective("{}");
    expect(!missingValue.ok() && !missingValue.error.empty(), "window document without a value array fails");

    const std::filesystem::path path = root / "managed-window-rules.toml";
    settings::Store store(path);
    std::string error;
    expect(store.load(&error), "window rule store loads");
    const json rule = {
        {"match",
         {{"app_id", "^kitty$"},
          {"title", {"^Term$", "^Terminal$"}},
          {"is_dialog", true}}},
        {"default_floating", true},
        {"default_floating_size_px", {{"width", 1020}, {"height", 900}}},
        {"default_position", {{"x", 10}, {"y", 20}, {"anchor", "top_left"}}},
        {"default_size", {800, 600}},
        {"title_bar_buttons", {"minimize", "close"}},
    };
    window_rules::setManagedRules(store, {rule});
    expect(store.serialize().find("[[window_rule]]") != std::string::npos, "window rules serialize as [[window_rule]]");
    expect(store.save(&error), "window rule store saves");
    settings::Store reloaded(path);
    expect(reloaded.load(&error), "window rule store reloads");
    const toml::array* array = reloaded.getArray("window_rule");
    expect(array != nullptr && array->size() == 1, "window rule table array round-trips");
    if (array != nullptr && array->size() == 1) {
      const json round = schema_values::tomlToJson(*array->get(0));
      expect(round == rule, "window rule nested match, arrays, position, and size round-trip");
    }
    reloaded.setTableArray("window_rule", {});
    expect(!reloaded.contains("window_rule"), "empty window rule list removes the key");

    const json base = {{"match", {{"app_id", "^base$"}}}};
    const json managed = {{"match", {{"app_id", "^managed$"}}}};
    const json later = {{"match", {{"app_id", "^later$"}}}};
    const json duplicate = {{"match", {{"app_id", "^duplicate$"}}}};
    window_rules::State state;
    state.effective = {base, managed, later, duplicate, duplicate};
    state.managed = {managed, duplicate, duplicate};
    state.savedManaged = {managed};
    const window_rules::Classification classification = window_rules::classifyEffective(state);
    expect(classification.origins[0] == window_rules::Origin::Inherited, "base rule is inherited");
    expect(classification.origins[1] == window_rules::Origin::Managed, "managed rule is classified");
    expect(classification.origins[2] == window_rules::Origin::Inherited, "later base rule is inherited");
    expect(classification.origins[3] == window_rules::Origin::Managed, "duplicate managed rule is classified");
    expect(classification.origins[4] == window_rules::Origin::Managed, "second duplicate is classified");
    expect(classification.inheritedCount == 2, "classification counts inherited rules");

    const json saved = {{"match", {{"app_id", "^saved$"}}}};
    window_rules::State deleted;
    deleted.effective = {saved};
    deleted.savedManaged = {saved};
    const window_rules::Classification deletedClassification =
        window_rules::classifyEffective(deleted);
    expect(
        deletedClassification.origins[0] == window_rules::Origin::SavedManaged
            && deletedClassification.inheritedCount == 0,
        "staged delete does not surface the saved rule as inherited"
    );
    const json edited = {{"match", {{"app_id", "^saved$"}}}, {"opacity", 0.5}};
    deleted.managed = {edited};
    const window_rules::Classification editedClassification = window_rules::classifyEffective(deleted);
    expect(
        editedClassification.origins[0] == window_rules::Origin::SavedManaged
            && editedClassification.inheritedCount == 0,
        "staged edit keeps the old saved rule out of inherited"
    );
    expect(
        window_rules::fingerprint({{"a", 1}, {"b", 2}})
            == window_rules::fingerprint({{"b", 2}, {"a", 1}}),
        "fingerprints are independent of key insertion order"
    );
    expect(window_rules::hasSelectors(managed), "app_id selector is detected");
    expect(!window_rules::hasSelectors({{"opacity", 0.8}}), "property-only rule has no selector");
    expect(
        window_rules::ruleSummary({{"default_floating_size", {{"width", 0.5}, {"height", 0.5}}}})
                .find("50%×50%")
            != std::string::npos,
        "rule summary keeps trailing zeros in percentages"
    );
  }

  void testWindowRuleValidation() {
    using nlohmann::json;
    const schema::Result legacy = schema::parse(kWindowRuleLegacySchema);
    expect(legacy.ok(), "legacy window rule schema parses");

    expect(window_rules::regexEscape("kitty.foo[1]") == "kitty\\.foo\\[1\\]", "regex escaping");
    expect(window_rules::exactRegex("kitty.foo") == "^kitty\\.foo$", "exact regex anchoring");
    expect(
        !window_rules::validatePatterns({{"match", {{"app_id", "^kitty$"}}}}).has_value(),
        "valid regex passes"
    );
    expect(
        window_rules::validatePatterns({{"match", {{"app_id", "("}}}}).has_value(),
        "invalid regex is rejected"
    );
    expect(
        window_rules::validateRule(json::object(), legacy.catalog).has_value(),
        "empty rule is rejected"
    );
    expect(
        window_rules::validateRule(
            {{"match", {{"app_id", "^kitty$"}}},
             {"default_position", {{"x", 10}}}},
            legacy.catalog
        ).has_value(),
        "one-coordinate position is rejected"
    );
    expect(
        window_rules::validateRule({{"bogus", true}}, legacy.catalog).has_value(),
        "unknown window rule key is rejected"
    );
    expect(
        window_rules::validateRule(
            {{"match", {{"app_id", "^kitty$"}}},
             {"default_floating_size_px", {{"width", 1020}, {"height", 900}}},
             {"default_position", {{"x", 0}, {"y", 0}, {"anchor", "top_left"}}}},
            legacy.catalog
        ).has_value() == false,
        "valid window rule passes"
    );
  }

  void testWindowRuleCatalog() {
    const schema::Result legacy = schema::parse(kWindowRuleLegacySchema);
    const schema::Result modern = schema::parse(kWindowRuleModernSchema);
    const schema::Result fraction = schema::parse(kWindowRuleFractionSchema);
    expect(legacy.ok() && modern.ok() && fraction.ok(), "window rule fixture schemas parse");

    expect(
        legacy.catalog.leaves("window_rule[]").empty(),
        "Catalog::leaves rejects window_rule[] placeholder paths"
    );
    const std::vector<window_rules::RuleField> fields = window_rules::fieldCatalog(legacy.catalog);
    expect(!fields.empty(), "window rule field catalog is populated without Catalog::leaves");
    const auto hasField = [&fields](std::string_view key) {
      return std::ranges::any_of(fields, [key](const window_rules::RuleField& field) {
        return field.key == key;
      });
    };
    expect(hasField("match.app_id"), "field catalog includes match.app_id");
    expect(hasField("default_floating_size_px.width"), "field catalog includes pixel size leaf");
    expect(hasField("border_width"), "field catalog includes live appearance leaf");
    expect(!hasField("border_color_focused"), "field catalog omits color fields");
    expect(hasField("default_position.x"), "field catalog includes position leaves");
    const auto appId = std::ranges::find_if(fields, [](const window_rules::RuleField& field) {
      return field.key == "match.app_id";
    });
    expect(appId != fields.end() && appId->group == "Match", "match fields are grouped");
    expect(appId != fields.end() && !appId->option.hasDefault, "rule fields synthesize no schema default");

    const window_rules::GeometryKeys legacyKeys = window_rules::geometryKeys(legacy.catalog);
    expect(legacyKeys.pixelTable == "default_floating_size_px", "legacy pixel size table is detected");
    expect(legacyKeys.hasSize(), "legacy schema has a size key");
    expect(legacyKeys.positionTable == "default_position", "position table is detected");
    const window_rules::GeometryKeys modernKeys = window_rules::geometryKeys(modern.catalog);
    expect(modernKeys.pixelTable.empty(), "modern schema has no pixel table");
    expect(modernKeys.sizeArray == "default_size", "modern default_size array is detected");
    expect(modernKeys.hasSize(), "modern schema has a size key");
    const window_rules::GeometryKeys fractionKeys = window_rules::geometryKeys(fraction.catalog);
    expect(
        fractionKeys.fractionTable == "default_floating_size",
        "fractional floating size table is detected"
    );
    expect(fractionKeys.hasSize(), "fractional schema has a size key");
  }

  void testWindowRuleDetection() {
    using nlohmann::json;
    const schema::Result legacy = schema::parse(kWindowRuleLegacySchema);
    const schema::Result modern = schema::parse(kWindowRuleModernSchema);
    const schema::Result fraction = schema::parse(kWindowRuleFractionSchema);
    expect(legacy.ok() && modern.ok() && fraction.ok(), "detection fixture schemas parse");

    const window_rules::WindowList windows = window_rules::parseWindowList(R"({
      "value": [
        {"id": "a", "app_id": "kitty", "title": "Term", "xdg_tag": "dev", "content_type": "none",
         "floating": true, "focused": true, "fullscreen": false, "maximized": false,
         "maximized_to_edges": false, "pinned": false, "parent": "", "output": "DP-1",
         "workspace": "DP-1:1", "x": 500, "y": 300, "w": 1020, "h": 900, "pid": 12,
         "visible": true, "xwayland": false}
      ]
    })");
    expect(windows.ok() && windows.windows.size() == 1, "window list parses");
    if (!windows.windows.empty()) {
      expect(
          windows.windows[0].appId == "kitty" && windows.windows[0].floating
              && windows.windows[0].focused && windows.windows[0].w == 1020,
          "window list fields parse"
      );
    }
    expect(!window_rules::parseWindowList("{").ok(), "malformed window list fails");
    const auto areas = window_rules::parseUsableAreas(
        "DP-1 \"AOC\"\n  Usable area: 3440x1312-17+1211\nDP-2 \"Other\"\n  Usable area: 1920x1080+0+0\n"
    );
    expect(areas.size() == 2, "usable areas parse");
    const auto first = areas.find("DP-1");
    expect(
        first != areas.end() && first->second.width == 3440 && first->second.height == 1312
            && first->second.x == -17 && first->second.y == 1211,
        "usable area dimensions and signed offsets parse"
    );

    window_rules::WindowInfo window;
    window.appId = "kitty";
    window.title = "Term";
    window.floating = true;
    window.visible = true;
    window.output = "DP-1";
    window.x = 500;
    window.y = 300;
    window.w = 1020;
    window.h = 900;
    const window_rules::UsableArea area{.width = 3440, .height = 1440, .x = 0, .y = 100};

    window_rules::CaptureOptions options;
    options.position = true;
    options.output = true;
    options.forceFloating = true;
    const json rule = window_rules::detectRule(window, area, legacy.catalog, options);
    expect(rule["match"]["app_id"] == "^kitty$", "detection captures an anchored app_id");
    expect(rule["default_floating"] == true, "force floating sets default_floating");
    expect(!rule["match"].contains("is_floating"), "detection never sets match.is_floating");
    expect(!rule["match"].contains("is_focused"), "detection never sets match.is_focused");
    expect(
        rule["default_floating_size_px"]["width"] == 1020
            && rule["default_floating_size_px"]["height"] == 900,
        "detection captures floating pixel size"
    );
    expect(
        rule["default_position"]["x"] == 500 && rule["default_position"]["y"] == 200
            && rule["default_position"]["anchor"] == "top_left",
        "detection captures usable-area-local position"
    );
    expect(rule["match"]["output"] == "^DP-1$", "detection captures the output regex");

    window_rules::WindowInfo tiled = window;
    tiled.floating = false;
    const json tiledRule = window_rules::detectRule(tiled, area, legacy.catalog, options);
    expect(
        !tiledRule.contains("default_floating_size_px") && !tiledRule.contains("default_position"),
        "tiled windows capture no geometry"
    );
    window_rules::WindowInfo fullscreen = window;
    fullscreen.fullscreen = true;
    expect(
        !window_rules::detectRule(fullscreen, area, legacy.catalog, options).contains("default_position"),
        "fullscreen windows capture no geometry"
    );
    window_rules::WindowInfo maximized = window;
    maximized.maximized = true;
    expect(
        !window_rules::detectRule(maximized, area, legacy.catalog, options)
             .contains("default_floating_size_px"),
        "maximized windows capture no geometry"
    );
    window_rules::WindowInfo maximizedToEdges = window;
    maximizedToEdges.maximizedToEdges = true;
    expect(
        !window_rules::detectRule(maximizedToEdges, area, legacy.catalog, options)
             .contains("default_floating_size_px"),
        "edge-maximized windows capture no geometry"
    );

    window_rules::WindowInfo untitled = window;
    untitled.appId.clear();
    const json titleRule = window_rules::detectRule(untitled, area, legacy.catalog, options);
    expect(!titleRule["match"].contains("app_id"), "empty app_id is omitted");
    expect(titleRule["match"]["title"] == "^Term$", "empty app_id falls back to the title");

    window_rules::CaptureOptions optional;
    optional.tag = true;
    optional.contentType = true;
    window_rules::WindowInfo plain = window;
    plain.xdgTag.clear();
    plain.contentType = "none";
    const json plainRule = window_rules::detectRule(plain, area, legacy.catalog, optional);
    expect(!plainRule["match"].contains("xdg_tag"), "empty xdg tag is omitted");
    expect(!plainRule["match"].contains("content_type"), "content_type none is omitted");

    const json modernRule = window_rules::detectRule(window, area, modern.catalog, options);
    expect(
        modernRule["default_size"] == json::array({1020, 900}),
        "modern default_size array is used when the pixel table is absent"
    );
    const json fractionRule = window_rules::detectRule(window, area, fraction.catalog, options);
    const double fractionWidth = fractionRule["default_floating_size"]["width"].get<double>();
    const double fractionHeight = fractionRule["default_floating_size"]["height"].get<double>();
    expect(
        std::abs(fractionWidth - 0.2965) < 0.0001 && std::abs(fractionHeight - 0.625) < 0.0001,
        "fractional size keys are used when pixel and array keys are absent"
    );
  }

  void testWindowRuleConfigValidation(const std::filesystem::path& root) {
    if (!command::exists("umbriel")) {
      std::cerr << "SKIP: window rule config validation (umbriel is not on PATH)\n";
      return;
    }
    const schema::Result live = schema::load();
    if (!live.ok()) {
      std::cerr << "SKIP: window rule config validation (live schema is unavailable)\n";
      return;
    }
    const window_rules::GeometryKeys keys = window_rules::geometryKeys(live.catalog);
    if (!keys.hasSize() && !keys.hasPosition()) {
      std::cerr << "SKIP: window rule config validation (live schema has no geometry keys)\n";
      return;
    }
    const std::filesystem::path directory = root / "window-rule-validate";
    std::filesystem::create_directories(directory);
    const std::filesystem::path config = directory / "config.toml";
    const std::filesystem::path managed = directory / "umbriel-settings.toml";
    {
      std::ofstream out(config);
      out << "[include.optional]\nfiles = [\"umbriel-settings.toml\"]\n";
    }
    nlohmann::json rule = {
        {"match", {{"app_id", "^kitty$"}}},
        {"default_floating", true},
    };
    if (!keys.pixelTable.empty()) {
      rule[keys.pixelTable] = {{"width", 1020}, {"height", 900}};
    } else if (!keys.sizeArray.empty()) {
      const schema::Option* size = live.catalog.find("window_rule[]." + keys.sizeArray);
      if (size != nullptr && size->kind == schema::Kind::FloatArray) {
        rule[keys.sizeArray] = nlohmann::json::array({1020.0, 900.0});
      } else {
        rule[keys.sizeArray] = nlohmann::json::array({1020, 900});
      }
    } else if (!keys.widthScalar.empty() && !keys.heightScalar.empty()) {
      rule[keys.widthScalar] = keys.scalarFraction ? nlohmann::json(0.35) : nlohmann::json(1020);
      rule[keys.heightScalar] = keys.scalarFraction ? nlohmann::json(0.35) : nlohmann::json(900);
    } else if (!keys.fractionTable.empty()) {
      rule[keys.fractionTable] = {{"width", 0.35}, {"height", 0.35}};
    }
    if (keys.hasPosition()) {
      rule[keys.positionTable] = {{"x", 0}, {"y", 0}, {"anchor", "top_left"}};
    }
    settings::Store store(managed);
    std::string error;
    expect(store.load(&error), "window validation store loads");
    window_rules::setManagedRules(store, {rule});
    expect(store.save(&error), "window validation managed file saves");
    const settings::ApplyResult result =
        settings::validateManagedSettings(config, managed, store.serialize());
    expect(result.ok, "window rule candidate passes umbriel config validate");
    if (!result.ok) {
      std::cerr << "window rule validation error: " << result.error << '\n';
    }
  }

  void testResolveOrigin() {
    schema::Option option{
        .path = "appearance.value",
        .kind = schema::Kind::Int,
        .defaultValue = 2,
        .hasDefault = true,
    };
    const std::string path = option.path;

    const schema_values::Resolution noBaseline =
        schema_values::resolveOrigin(option, nlohmann::json(5), std::nullopt, {{path, 2}});
    expect(noBaseline.origin == schema_values::Origin::Managed, "managed origin");
    expect(noBaseline.staged, "managed origin is staged without a baseline");

    const schema_values::Resolution pending =
        schema_values::resolveOrigin(option, std::nullopt, nlohmann::json(5), {{path, 7}});
    expect(pending.origin == schema_values::Origin::PendingReset, "pending reset origin");
    expect(!pending.staged, "pending reset is not a staged value");

    expect(
        schema_values::resolveOrigin(option, std::nullopt, std::nullopt, {{path, 7}}).origin
            == schema_values::Origin::Inherited,
        "inherited origin"
    );
    expect(
        schema_values::resolveOrigin(option, std::nullopt, std::nullopt, {{path, 2}}).origin
            == schema_values::Origin::Default,
        "default origin from effective value"
    );
    expect(
        schema_values::resolveOrigin(option, std::nullopt, std::nullopt, {}).origin
            == schema_values::Origin::Default,
        "default origin from schema"
    );
    schema::Option noDefault{
        .path = "appearance.none",
        .kind = schema::Kind::String,
    };
    expect(
        schema_values::resolveOrigin(noDefault, std::nullopt, std::nullopt, {}).origin
            == schema_values::Origin::Unset,
        "unset origin"
    );

    const schema_values::Resolution shadowed =
        schema_values::resolveOrigin(option, nlohmann::json(5), nlohmann::json(5), {{path, 7}});
    expect(shadowed.origin == schema_values::Origin::NotActive, "not active origin");
    expect(!shadowed.staged, "shadowed saved value is not staged");

    const schema_values::Resolution activeManaged =
        schema_values::resolveOrigin(option, nlohmann::json(5), nlohmann::json(5), {{path, 5}});
    expect(activeManaged.origin == schema_values::Origin::Managed, "active managed value is not inactive");
    expect(!activeManaged.staged, "active managed value is not staged");

    const schema_values::Resolution stagedShadowed =
        schema_values::resolveOrigin(option, nlohmann::json(6), nlohmann::json(5), {{path, 7}});
    expect(stagedShadowed.origin == schema_values::Origin::NotActive,
           "a staged edit to a shadowed value remains not active");
    expect(stagedShadowed.staged, "shadowed staged edit is marked staged");

    const schema_values::Resolution stagedManaged =
        schema_values::resolveOrigin(option, nlohmann::json(6), nlohmann::json(5), {{path, 5}});
    expect(stagedManaged.origin == schema_values::Origin::Managed, "staged managed value stays managed");
    expect(stagedManaged.staged, "staged managed value is marked staged");
  }

  void testMissingSectionError() {
    expect(
        schema_values::isMissingSectionError("output", "error: unknown config key: output"),
        "missing section error is recognized"
    );
    expect(
        !schema_values::isMissingSectionError("output", "error: unknown config key: output.DP-1"),
        "missing child key is not a missing section"
    );
    expect(
        !schema_values::isMissingSectionError("output", "error: unknown config key: layout"),
        "another section name is not a missing section"
    );
    expect(
        !schema_values::isMissingSectionError("output", "could not connect to Umbriel"),
        "unrelated error is not a missing section"
    );
  }

  void testAppearanceReset(const std::filesystem::path& root) {
    const schema::Result parsed = schema::parse(kSchema);
    const std::filesystem::path path = root / "managed.toml";
    settings::Store store(path);
    std::string error;
    expect(store.load(&error), "managed store loads");

    store.setBool("appearance.enabled", false);
    store.setInt("appearance.count", 3);
    store.setString("colors.background", "#ffffff");
    store.setBool("general.xwayland", false);

    const auto captured = schema_values::captureManagedValues(store, parsed.catalog, "appearance");
    expect(captured.contains("appearance.enabled") && captured.contains("appearance.count"), "captures appearance leaves");
    expect(!captured.contains("colors.background"), "capture ignores colors");

    expect(schema_values::resetAppearance(store, parsed.catalog) == 2, "reset removes appearance leaves");
    expect(!store.contains("appearance.enabled") && !store.contains("appearance.count"), "appearance leaves removed");
    expect(store.contains("colors.background"), "reset leaves colors untouched");
    expect(store.contains("general.xwayland"), "reset leaves general untouched");
  }

  void testInputReset(const std::filesystem::path& root) {
    const schema::Result parsed = schema::parse(kSchema);
    const std::filesystem::path path = root / "managed-input.toml";
    settings::Store store(path);
    std::string error;
    expect(store.load(&error), "input managed store loads");

    store.setInt("input.keyboard.repeat_rate", 40);
    store.setBool("input.touchpad.tap", false);
    store.setDouble("input.touchpad.scroll_factor.horizontal", 1.2);
    store.setDouble("input.touchpad.scroll_factor.vertical", 1.4);
    store.setDoubleArray("input.tablet.calibration_matrix", {1.0, 0.0, 0.0, 0.0, 1.0, 0.0});
    store.setString("input.cursor.theme", "Adwaita");
    store.setInt("input.cursor.size", 24);
    toml::table device;
    device.insert("name", "Example Mouse");
    store.setTable("input.device", std::move(device));
    store.setString("colors.background", "#ffffff");
    store.setBool("general.xwayland", false);
    store.setString("output.eDP-1.mode", "1920x1080");

    expect(schema_values::resetInput(store, parsed.catalog) == 4, "reset removes generic input leaves");
    expect(!store.contains("input.keyboard.repeat_rate"), "input keyboard leaves removed");
    expect(!store.contains("input.touchpad.tap"), "input touchpad leaves removed");
    expect(!store.contains("input.touchpad.scroll_factor"), "input scroll factor removed");
    expect(!store.contains("input.touchpad.scroll_factor.horizontal")
               && !store.contains("input.touchpad.scroll_factor.vertical"),
           "input scroll factor children removed");
    expect(!store.contains("input.tablet.calibration_matrix"), "input float array removed");
    expect(store.contains("input.cursor.theme"), "reset keeps cursor theme");
    expect(store.contains("input.cursor.size"), "reset keeps cursor size");
    expect(store.contains("input.device"), "reset keeps per-device rules");
    expect(store.contains("colors.background"), "reset leaves colors untouched");
    expect(store.contains("general.xwayland"), "reset leaves general untouched");
    expect(store.contains("output.eDP-1.mode"), "reset leaves output untouched");
  }

  void testAppearanceMeta() {
    const auto& sections = schema_meta::appearanceSections();
    expect(sections.size() == 5, "appearance section count");

    std::set<std::string> paths;
    std::set<std::string> sectionIds;
    for (const schema_meta::Section& section : sections) {
      expect(sectionIds.insert(section.id).second, "appearance section ids are unique");
      for (const std::string& path : section.paths) {
        expect(paths.insert(path).second, "appearance section paths are unique");
        const schema_meta::FieldMeta meta = schema_meta::fieldMeta(path);
        expect(!meta.label.empty(), "appearance leaf has a label");
        expect(!meta.description.empty(), "appearance leaf has a description");
      }
    }
    expect(paths.size() == 46, "appearance curated leaf count");
    expect(schema_meta::fieldMeta("appearance.border_width").unit == "px", "px unit");
    expect(schema_meta::fieldMeta("appearance.drag_opacity").unit.empty(), "factor unit");
    expect(schema_meta::fieldMeta("appearance.tab_bar.max_tabs").unit.empty(), "count unit");

    const schema_meta::FieldMeta fallback = schema_meta::fieldMeta("future.some_width");
    expect(fallback.label == "Some Width", "auto label");
    expect(fallback.unit == "px", "auto unit");
  }

  void testInputMeta() {
    const auto& sections = schema_meta::inputSections();
    expect(sections.size() == 8, "input section count");

    std::set<std::string> paths;
    std::set<std::string> sectionIds;
    for (const schema_meta::Section& section : sections) {
      expect(sectionIds.insert(section.id).second, "input section ids are unique");
      for (const std::string& path : section.paths) {
        expect(paths.insert(path).second, "input section paths are unique");
        const schema_meta::FieldMeta meta = schema_meta::fieldMeta(path);
        expect(!meta.label.empty(), "input leaf has a label");
        expect(!meta.description.empty(), "input leaf has a description");
      }
    }
    expect(paths.size() == 53, "input curated leaf count");
    expect(schema_meta::fieldMeta("input.keyboard.repeat_rate").unit == "Hz", "repeat rate unit");
    expect(schema_meta::fieldMeta("input.keyboard.repeat_delay").unit == "ms", "repeat delay unit");
    expect(schema_meta::fieldMeta("input.drag_edge_scroll.delay_ms").unit == "ms", "drag delay unit");
    expect(schema_meta::fieldMeta("input.drag_edge_scroll.trigger_zone").unit == "px", "trigger zone unit");
    expect(schema_meta::fieldMeta("input.drag_edge_scroll.max_speed").unit == "px/s", "max speed unit");
    expect(schema_meta::fieldMeta("input.mouse.sensitivity").unit.empty(), "sensitivity is unitless");
    expect(schema_meta::fieldMeta("input.touchpad.scroll_factor").unit.empty(), "scroll factor is unitless");
    expect(!paths.contains("input.cursor.theme") && !paths.contains("input.cursor.size"),
           "cursor theme/size are not curated");
    expect(!paths.contains("input.touchpad.scroll_factor.horizontal")
               && !paths.contains("input.touchpad.scroll_factor.vertical"),
           "scroll factor children are not curated");
  }

  void testLayoutReset(const std::filesystem::path& root) {
    const schema::Result parsed = schema::parse(kSchema);
    const std::filesystem::path path = root / "managed-layout.toml";
    settings::Store store(path);
    std::string error;
    expect(store.load(&error), "layout managed store loads");

    store.setString("layout.mode", "master");
    store.setInt("layout.gap", 12);
    store.setBool("workspaces.back_and_forth", true);
    store.setDouble("overview.zoom", 0.7);
    store.setString("output.DP-1.layout.mode", "dwindle");
    store.setDouble("output.DP-1.layout.scrolling.default_extent_fraction", 0.6);
    store.setString("output.DP-1.workspace_axis", "horizontal");
    store.setBool("output.DP-1.cyclic_workspaces", true);
    store.setInt("output.DP-1.workspaces", 6);
    store.setInt("output.DP-1.min_workspaces", 2);
    store.setIntArray("output.DP-1.position", {0, 0});
    store.setString("output.DP-1.mode", "3440x1440@144");
    toml::table workspaceRule;
    workspaceRule.insert("index", 1);
    workspaceRule.insert("output", "DP-1");
    store.setTableArray("workspace", {workspaceRule});
    store.setString("colors.background", "#ffffff");
    store.setBool("general.xwayland", false);

    expect(schema_values::resetLayout(store, parsed.catalog, {"DP-1"}) == 8, "reset removes layout overrides");
    expect(!store.contains("layout.mode") && !store.contains("layout.gap"), "global layout removed");
    expect(!store.contains("workspaces.back_and_forth"), "workspace behavior removed");
    expect(!store.contains("overview.zoom"), "overview settings removed");
    expect(!store.contains("workspace"), "managed workspace rules removed");
    expect(!store.contains("output.DP-1.layout"), "per-output layout table removed");
    expect(!store.contains("output.DP-1.layout.mode"), "per-output layout mode removed");
    expect(!store.contains("output.DP-1.layout.scrolling.default_extent_fraction"),
           "per-output extent removed");
    expect(!store.contains("output.DP-1.workspace_axis"), "per-output workspace axis removed");
    expect(!store.contains("output.DP-1.cyclic_workspaces"), "per-output cyclic setting removed");
    expect(store.contains("output.DP-1.workspaces"), "workspace inventory kept");
    expect(store.contains("output.DP-1.min_workspaces"), "minimum workspace count kept");
    expect(store.contains("output.DP-1.position"), "output position kept");
    expect(store.contains("output.DP-1.mode"), "output mode kept");
    expect(store.contains("colors.background"), "layout reset leaves colors untouched");
    expect(store.contains("general.xwayland"), "layout reset leaves general untouched");
  }

  void testHotCornersReset(const std::filesystem::path& root) {
    const schema::Result parsed = schema::parse(kSchema);
    const std::filesystem::path path = root / "managed-hot-corners.toml";
    settings::Store store(path);
    std::string error;
    expect(store.load(&error), "hot-corner store loads");

    store.setBool("hot_corners.top_left.enabled", true);
    store.setInt("hot_corners.top_left.delay_ms", 750);
    store.setString("hot_corners.top_left.action", "overview-open");
    store.setBool("general.xwayland", false);
    store.setString("colors.background", "#ffffff");
    store.setString("output.eDP-1.mode", "1920x1080");

    expect(schema_values::resetHotCorners(store, parsed.catalog) == 3, "reset removes hot-corner leaves");
    expect(!store.contains("hot_corners.top_left.enabled"), "hot-corner enabled removed");
    expect(!store.contains("hot_corners.top_left.delay_ms"), "hot-corner delay removed");
    expect(!store.contains("hot_corners.top_left.action"), "hot-corner action removed");
    expect(store.contains("general.xwayland"), "hot-corner reset keeps general");
    expect(store.contains("colors.background"), "hot-corner reset keeps colors");
    expect(store.contains("output.eDP-1.mode"), "hot-corner reset keeps output");
  }

  void testAutostartReset(const std::filesystem::path& root) {
    const std::filesystem::path path = root / "managed-autostart.toml";
    settings::Store store(path);
    std::string error;
    expect(store.load(&error), "autostart store loads");

    store.setStringArray("general.autostart", {"noctalia", "kitty"});
    store.setBool("general.xwayland", false);
    store.setString("colors.background", "#ffffff");

    expect(schema_values::resetAutostart(store) == 1, "reset removes the managed autostart list");
    expect(!store.contains("general.autostart"), "autostart override removed");
    expect(store.contains("general.xwayland"), "autostart reset keeps other general keys");
    expect(store.contains("colors.background"), "autostart reset keeps colors");
  }

  void testLayoutMeta() {
    const auto& sections = schema_meta::layoutSections();
    expect(sections.size() == 9, "layout section count");

    std::set<std::string> paths;
    std::set<std::string> sectionIds;
    for (const schema_meta::Section& section : sections) {
      expect(sectionIds.insert(section.id).second, "layout section ids are unique");
      for (const std::string& path : section.paths) {
        expect(paths.insert(path).second, "layout section paths are unique");
        const schema_meta::FieldMeta meta = schema_meta::fieldMeta(path);
        expect(!meta.label.empty(), "layout leaf has a label");
        expect(!meta.description.empty(), "layout leaf has a description");
      }
    }
    expect(paths.size() == 34, "layout curated leaf count");
    expect(schema_meta::fieldMeta("layout.gap").unit == "px", "layout gap unit");
    expect(schema_meta::fieldMeta("layout.struts.left").unit == "px", "strut unit");
    expect(schema_meta::fieldMeta("layout.master.default_width_fraction").unit.empty(), "fraction unit");
    expect(schema_meta::fieldMeta("overview.scroll_factor_horizontal").unit.empty(), "scroll factor unit");
    expect(
        schema_meta::fieldMeta("output.<name>.layout.mode").label == "Layout mode",
        "output layout mode label"
    );
    for (const std::string_view path :
         {"workspace[].layout.mode", "workspace[].layout.gap", "workspace[].layout.struts.left",
          "workspace[].layout.struts.right", "workspace[].layout.struts.top",
          "workspace[].layout.struts.bottom", "workspace[].layout.scrolling.default_extent_fraction",
          "workspace[].layout.master.position", "workspace[].layout.master.default_width_fraction",
          "workspace[].layout.dwindle.preserve_split", "workspace[].layout.new_exits_fullscreen"}) {
      const schema_meta::FieldMeta meta = schema_meta::fieldMeta(path);
      expect(!meta.label.empty(), "workspace rule field has a label");
      expect(!meta.description.empty(), "workspace rule field has a description");
    }
    expect(schema_meta::fieldMeta("workspace[].layout.gap").unit == "px", "workspace rule gap unit");
    expect(schema_meta::fieldMeta("workspace[].layout.struts.left").unit == "px", "workspace rule strut unit");
    expect(
        schema_meta::fieldMeta("workspace[].layout.scrolling.default_extent_fraction").unit.empty(),
        "workspace rule fraction unit"
    );
  }

  void testAdvancedMeta() {
    using schema_meta::ownerPage;
    using schema_meta::readOnlyReason;

    expect(ownerPage("appearance.border_width") == "Appearance", "appearance owner");
    expect(ownerPage("input.cursor.theme") == "Cursors", "cursor theme owner");
    expect(ownerPage("input.cursor.size") == "Cursors", "cursor size owner");
    expect(ownerPage("input.keyboard.layout") == "Input", "input owner");
    expect(ownerPage("layout.gap") == "Layout", "layout owner");
    expect(ownerPage("workspaces.back_and_forth") == "Layout", "workspaces owner");
    expect(ownerPage("workspace[].layout.mode") == "Layout", "workspace rules owner");
    expect(ownerPage("window_rule[].match.app_id") == "Window Rules", "window rules owner");
    expect(ownerPage("output.DP-1.layout.mode") == "Displays", "output owner");
    expect(ownerPage("keybinds.Super+Q.action") == "Keybinds", "keybinds owner");
    expect(ownerPage("hot_corners.top_left.action") == "Hot Corners", "hot corners owner");
    expect(ownerPage("general.autostart") == "Autostart", "autostart owner");
    expect(ownerPage("general.mod_key") == "General", "general mod key owner");
    expect(ownerPage("general.xwayland") == "General", "general xwayland owner");
    expect(ownerPage("general.xwayland_primary_output").empty(), "primary output remains unowned");
    expect(ownerPage("events.lid_close").empty(), "unowned scalar");

    expect(
        readOnlyReason("colors.background", schema::Kind::String) == "Theme-owned",
        "colors read-only reason"
    );
    expect(
        readOnlyReason("appearance.border_width", schema::Kind::Int) == "Owned by Appearance",
        "owned read-only reason"
    );
    expect(
        readOnlyReason("keybinds.Super+Q.action", schema::Kind::String) == "Owned by Keybinds",
        "keybinds read-only reason"
    );
    expect(
        readOnlyReason("output.<name>.layout.mode", schema::Kind::Enum) == "Owned by Displays",
        "output read-only reason"
    );
    expect(
        readOnlyReason("window_rule[].match.title", schema::Kind::String) == "Window Rules page",
        "window rule read-only reason"
    );
    expect(
        readOnlyReason("input.device[].name", schema::Kind::String) == "File-managed rule list",
        "per-device read-only reason"
    );
    expect(
        readOnlyReason("workspace[].layout.mode", schema::Kind::Enum) == "File-managed rule list",
        "workspace rule read-only reason"
    );
    expect(
        readOnlyReason("effects.blur_enabled", schema::Kind::Bool) == "Preset/file-managed",
        "effects read-only reason"
    );
    expect(
        readOnlyReason("include.files", schema::Kind::StringArray) == "File/restart-managed",
        "include read-only reason"
    );
    expect(
        readOnlyReason("drm.device", schema::Kind::String) == "File/restart-managed",
        "drm read-only reason"
    );
    expect(
        readOnlyReason("global_shortcuts.<app>.<id>", schema::Kind::String) == "Keybinds page",
        "global shortcuts read-only reason"
    );
    expect(
        readOnlyReason("animation.some_table", schema::Kind::Table) == "Container",
        "container read-only reason"
    );
    expect(
        readOnlyReason("animation.beziers.<name>", schema::Kind::FloatArray) == "Unsupported type",
        "unsupported read-only reason"
    );
    expect(
        readOnlyReason("colors.background", schema::Kind::Color) == "Theme-owned",
        "color theme reason wins"
    );
    expect(!readOnlyReason("events.lid_close", schema::Kind::String).has_value(), "safe scalar is editable");
    expect(!readOnlyReason("general.xwayland_primary_output", schema::Kind::String).has_value(),
           "primary output is editable");

    expect(schema_meta::isEditableKind(schema::Kind::Bool), "bool editable");
    expect(schema_meta::isEditableKind(schema::Kind::Int), "int editable");
    expect(schema_meta::isEditableKind(schema::Kind::Float), "float editable");
    expect(schema_meta::isEditableKind(schema::Kind::String), "string editable");
    expect(schema_meta::isEditableKind(schema::Kind::Enum), "enum editable");
    expect(!schema_meta::isEditableKind(schema::Kind::StringArray), "string array not editable");
    expect(!schema_meta::isEditableKind(schema::Kind::FloatArray), "float array not editable");
    expect(!schema_meta::isEditableKind(schema::Kind::Table), "table not editable");
    expect(!schema_meta::isEditableKind(schema::Kind::Map), "map not editable");
    expect(!schema_meta::isEditableKind(schema::Kind::Color), "color not editable");
    expect(!schema_meta::isEditableKind(schema::Kind::Unknown), "unknown not editable");

    expect(schema_meta::sectionTitle("drm") == "DRM", "DRM section title");
    expect(schema_meta::sectionTitle("window_rule") == "Window rules", "window rule section title");
    expect(schema_meta::sectionTitle("global_shortcuts") == "Global shortcuts", "global shortcuts title");
    expect(schema_meta::sectionTitle("new_section") == "New Section", "fallback section title");
    expect(
        schema_meta::fieldMeta("hot_corners.top_left.delay_ms").unit == "ms",
        "hot-corner delay unit"
    );
    expect(
        schema_meta::fieldMeta("hot_corners.top_left.action").label == "Action",
        "hot-corner action label"
    );
  }

  void testAdvancedCounts() {
    const schema::Result parsed = schema::parse(kSchema);
    expect(parsed.ok(), "count fixture parses");
    const schema_meta::SchemaCounts counts = schema_meta::schemaCounts(parsed.catalog);
    expect(counts.totalOptions == parsed.catalog.options.size(), "schema count total matches options");
    expect(
        counts.containers + counts.editableLeaves + counts.readOnlyLeaves + counts.fileManagedPaths
            == counts.totalOptions,
        "schema counts reconcile"
    );
    expect(counts.sections == 9, "schema count sections");

    const schema::Option* enabled = parsed.catalog.find("appearance.enabled");
    const schema::Option* placeholder = parsed.catalog.find("animation.beziers.<name>");
    expect(enabled != nullptr && placeholder != nullptr, "count search fixtures exist");
    if (enabled != nullptr) {
      expect(schema_meta::matchesAdvancedQuery("appearance", "appearance", *enabled), "search matches section title");
      expect(schema_meta::matchesAdvancedQuery("enabled", "appearance", *enabled), "search matches field label");
      expect(!schema_meta::matchesAdvancedQuery("not-present", "appearance", *enabled), "search rejects misses");
    }
    if (placeholder != nullptr) {
      expect(
          schema_meta::matchesAdvancedQuery("beziers", "animation", *placeholder),
          "search matches placeholder path"
      );
      expect(
          schema_meta::matchesAdvancedQuery("animations", "animation", *placeholder),
          "search matches placeholder section title"
      );
    }
  }

  void testAdvancedTabIds() {
    using schema_meta::advancedTabId;

    expect(advancedTabId("animation") == "animation", "animation tab");
    expect(advancedTabId("effects") == "effects", "effects tab");
    expect(advancedTabId("colors") == "effects", "colors join effects tab");
    expect(advancedTabId("window_rule") == "rules", "window rules tab");
    expect(advancedTabId("layer_rule") == "rules", "layer rules tab");
    expect(advancedTabId("scratchpad") == "rules", "scratchpad tab");
    expect(advancedTabId("security_context_rule") == "rules", "security context rules tab");
    expect(advancedTabId("drm") == "system", "drm tab");
    expect(advancedTabId("environment") == "system", "environment tab");
    expect(advancedTabId("include") == "system", "include tab");
    expect(advancedTabId("events") == "system", "events tab");
    expect(advancedTabId("screencast") == "system", "screencast tab");
    expect(advancedTabId("global_shortcuts") == "system", "global shortcuts tab");
    expect(advancedTabId("appearance") == "other", "appearance stays in other");
    expect(advancedTabId("input") == "other", "input stays in other");
    expect(advancedTabId("layout") == "other", "layout stays in other");
    expect(advancedTabId("general") == "other", "general stays in other");
    expect(advancedTabId("hot_corners") == "other", "hot corners stays in other");
    expect(advancedTabId("keybinds") == "other", "keybinds stays in other");
    expect(advancedTabId("output") == "other", "output stays in other");
    expect(advancedTabId("overview") == "other", "overview stays in other");
    expect(advancedTabId("workspace") == "other", "workspace stays in other");
    expect(advancedTabId("workspaces") == "other", "workspaces stays in other");
    expect(advancedTabId("new_section") == "other", "unknown sections stay in other");
  }

  void testLiveSchema() {
    if (!command::exists("umbriel")) {
      std::cout << "SKIP: live schema check (umbriel is not on PATH)\n";
      return;
    }
    const schema::Result result = schema::load();
    expect(result.ok(), "live schema loads");
    if (!result.ok()) {
      return;
    }

    std::set<std::string> schemaPaths;
    std::set<std::string> schemaSections;
    for (const schema::Option& option : result.catalog.options) {
      expect(schemaPaths.insert(option.path).second, "live schema paths are unique");
      if (option.kind == schema::Kind::Unknown) {
        std::cout << "unknown future schema type: " << option.path << '\n';
      }
      const std::size_t dot = option.path.find('.');
      std::string section(option.path.substr(0, dot));
      if (section.ends_with("[]")) {
        section.resize(section.size() - 2);
      }
      schemaSections.insert(std::move(section));
    }
    const schema_meta::SchemaCounts counts = schema_meta::schemaCounts(result.catalog);
    expect(counts.totalOptions == result.catalog.options.size(), "live schema count total is consistent");
    expect(
        counts.containers + counts.editableLeaves + counts.readOnlyLeaves + counts.fileManagedPaths
            == counts.totalOptions,
        "live schema counts reconcile"
    );
    expect(counts.sections == schemaSections.size(), "live schema section count is consistent");
    expect(
        counts.editableLeaves > 0 && counts.readOnlyLeaves > 0 && counts.fileManagedPaths > 0,
        "live schema has editable, read-only, and file-managed options"
    );

    const schema::Option* primaryOutput = result.catalog.find("general.xwayland_primary_output");
    expect(
        primaryOutput != nullptr && schema_meta::isEditableKind(primaryOutput->kind)
            && !schema_meta::readOnlyReason(primaryOutput->path, primaryOutput->kind).has_value(),
        "primary output is an editable advanced scalar"
    );
    const schema::Option* lidClose = result.catalog.find("events.lid_close");
    expect(
        lidClose != nullptr && !schema_meta::readOnlyReason(lidClose->path, lidClose->kind).has_value(),
        "events scalar is editable in Advanced"
    );

    const std::vector<const schema::Option*> leaves = result.catalog.leaves("appearance");
    expect(leaves.size() >= 46, "live appearance schema has at least 46 leaves");
    for (const schema_meta::Section& section : schema_meta::appearanceSections()) {
      for (const std::string& path : section.paths) {
        expect(result.catalog.find(path) != nullptr, "curated appearance path exists in live schema");
      }
    }
    for (const schema::Option* option : leaves) {
      if (option->kind == schema::Kind::Unknown) {
        std::cout << "unknown future schema type: " << option->path << '\n';
      }
    }

    const std::vector<const schema::Option*> inputLeaves = result.catalog.leaves("input");
    expect(inputLeaves.size() >= 55, "live input schema has at least 55 leaves");
    std::set<std::string> curatedInput;
    for (const schema_meta::Section& section : schema_meta::inputSections()) {
      for (const std::string& path : section.paths) {
        curatedInput.insert(path);
        expect(result.catalog.find(path) != nullptr, "curated input path exists in live schema");
      }
    }
    expect(result.catalog.find("input.cursor.theme") != nullptr, "live cursor theme exists");
    expect(result.catalog.find("input.cursor.size") != nullptr, "live cursor size exists");
    expect(!curatedInput.contains("input.cursor.theme") && !curatedInput.contains("input.cursor.size"),
           "cursor theme/size are not generic input rows");
    expect(result.catalog.find("input.touchpad.scroll_factor.horizontal") != nullptr,
           "live scroll factor horizontal child exists");
    expect(result.catalog.find("input.touchpad.scroll_factor.vertical") != nullptr,
           "live scroll factor vertical child exists");
    for (const schema::Option* option : inputLeaves) {
      if (option->kind == schema::Kind::Unknown) {
        std::cout << "unknown future input schema type: " << option->path << '\n';
      }
    }

    const std::vector<const schema::Option*> layoutLeaves = result.catalog.leaves("layout");
    const std::vector<const schema::Option*> workspaceLeaves = result.catalog.leaves("workspaces");
    const std::vector<const schema::Option*> overviewLeaves = result.catalog.leaves("overview");
    expect(layoutLeaves.size() >= 25, "live layout schema has at least 25 leaves");
    expect(
        layoutLeaves.size() + workspaceLeaves.size() + overviewLeaves.size() >= 34,
        "live layout/workspaces/overview schema has at least 34 leaves"
    );
    for (const schema_meta::Section& section : schema_meta::layoutSections()) {
      for (const std::string& path : section.paths) {
        expect(result.catalog.find(path) != nullptr, "curated layout path exists in live schema");
      }
    }
    const schema::Option* exits = result.catalog.find("layout.new_exits_fullscreen");
    expect(
        exits != nullptr && exits->kind == schema::Kind::EnumOrArray,
        "new_exits_fullscreen is enum_or_array"
    );
    expect(result.catalog.find("output.<name>.layout.mode") != nullptr, "output layout mode placeholder");
    expect(
        result.catalog.find("output.<name>.layout.scrolling.default_extent_fraction") != nullptr,
        "output layout extent placeholder"
    );
    expect(result.catalog.find("output.<name>.workspace_axis") != nullptr, "output workspace axis placeholder");
    expect(
        result.catalog.find("output.<name>.cyclic_workspaces") != nullptr,
        "output cyclic workspaces placeholder"
    );
    for (const std::string_view path :
         {"workspace[].layout.mode", "workspace[].layout.gap", "workspace[].layout.struts.left",
          "workspace[].layout.struts.right", "workspace[].layout.struts.top",
          "workspace[].layout.struts.bottom", "workspace[].layout.scrolling.default_extent_fraction",
          "workspace[].layout.master.position", "workspace[].layout.master.default_width_fraction",
          "workspace[].layout.dwindle.preserve_split", "workspace[].layout.new_exits_fullscreen"}) {
      expect(result.catalog.find(path) != nullptr, "focused workspace rule path exists in live schema");
    }

    const std::vector<const schema::Option*> hotCornerLeaves = result.catalog.leaves("hot_corners");
    expect(hotCornerLeaves.size() >= 12, "live hot-corner schema has at least 12 leaves");
    const schema::Option* autostart = result.catalog.find("general.autostart");
    expect(
        autostart != nullptr && autostart->kind == schema::Kind::StringArray,
        "general.autostart is a string array"
    );

    const std::vector<window_rules::RuleField> windowFields =
        window_rules::fieldCatalog(result.catalog);
    const window_rules::GeometryKeys windowGeometry = window_rules::geometryKeys(result.catalog);
    expect(!windowFields.empty(), "live schema exposes window rule fields without Catalog::leaves");
    expect(
        std::ranges::any_of(windowFields, [](const window_rules::RuleField& field) {
          return field.key == "match.app_id";
        }),
        "live window rule fields include match.app_id"
    );
    expect(windowGeometry.hasSize(), "live window rule schema exposes a floating-size key");
  }

} // namespace

int main() {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() / ("umbriel-settings-schema-test-" + std::to_string(::getpid()));
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root);

  testSchemaParse();
  testFlattenJson();
  testTomlToJson();
  testStoreTableArray(root);
  testWorkspacesParse();
  testWorkspaceRules(root);
  testWorkspaceRuleTruth();
  testWindowRules(root);
  testWindowRuleValidation();
  testWindowRuleCatalog();
  testWindowRuleDetection();
  testWindowRuleConfigValidation(root);
  testResolveOrigin();
  testMissingSectionError();
  testAppearanceReset(root);
  testInputReset(root);
  testLayoutReset(root);
  testHotCornersReset(root);
  testAutostartReset(root);
  testAppearanceMeta();
  testInputMeta();
  testLayoutMeta();
  testAdvancedMeta();
  testAdvancedCounts();
  testAdvancedTabIds();
  testLiveSchema();

  std::filesystem::remove_all(root);
  if (g_failures != 0) {
    std::cerr << g_failures << " test(s) failed\n";
    return 1;
  }
  std::cout << "all schema tests passed\n";
  return 0;
}
