#include "core/workspaces.h"

#include "core/command.h"

#include <algorithm>
#include <chrono>
#include <string>
#include <string_view>
#include <utility>

#include <nlohmann/json.hpp>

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

  std::string jsonString(const nlohmann::json& value, std::string_view key) {
    const auto found = value.find(std::string(key));
    return found != value.end() && found->is_string() ? found->get<std::string>() : std::string{};
  }

  bool jsonBool(const nlohmann::json& value, std::string_view key) {
    const auto found = value.find(std::string(key));
    return found != value.end() && found->is_boolean() ? found->get<bool>() : false;
  }

  int jsonInt(const nlohmann::json& value, std::string_view key) {
    const auto found = value.find(std::string(key));
    return found != value.end() && found->is_number_integer() ? found->get<int>() : 0;
  }

} // namespace

namespace workspaces {

  State parse(std::string_view json) {
    State state;
    try {
      const nlohmann::json document = nlohmann::json::parse(json);
      if (!document.is_array()) {
        state.error = "workspace document is not an array";
        return state;
      }
      for (const nlohmann::json& entry : document) {
        if (!entry.is_object()) {
          continue;
        }
        Workspace workspace;
        workspace.id = jsonString(entry, "id");
        workspace.name = jsonString(entry, "name");
        workspace.output = jsonString(entry, "output");
        workspace.index = jsonInt(entry, "index");
        workspace.active = jsonBool(entry, "active");
        workspace.focused = jsonBool(entry, "focused");
        workspace.occupied = jsonBool(entry, "occupied");
        workspace.named = jsonBool(entry, "named");
        workspace.layoutOverride = jsonBool(entry, "layout_override");
        workspace.layout = jsonString(entry, "layout");
        workspace.windowCount = jsonInt(entry, "window_count");
        state.workspaces.push_back(std::move(workspace));
      }
    } catch (const nlohmann::json::exception& error) {
      state.error = std::string("could not parse workspaces: ") + error.what();
    }
    return state;
  }

  State query() {
    const command::Result result =
        command::run({"umbriel", "workspaces", "--json"}, std::chrono::seconds(10));
    if (!result.ok()) {
      State state;
      state.error = trim(result.err);
      if (state.error.empty()) {
        state.error = trim(result.out);
      }
      if (state.error.empty()) {
        state.error = "could not read the runtime workspaces";
      }
      return state;
    }
    return parse(result.out);
  }

} // namespace workspaces
