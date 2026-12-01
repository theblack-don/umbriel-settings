#include "core/umbriel.h"

#include "core/command.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <toml++/toml.hpp>
#include <utility>
#include <vector>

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

  std::string jsonString(const nlohmann::json& value, std::string_view key, std::string fallback = {}) {
    const auto it = value.find(std::string(key));
    if (it == value.end() || !it->is_string()) {
      return fallback;
    }
    return it->get<std::string>();
  }

  const nlohmann::json* jsonValue(const nlohmann::json& value, std::string_view key) {
    const auto it = value.find(std::string(key));
    return it == value.end() ? nullptr : &*it;
  }

  void parseColors(const nlohmann::json& value, umbriel::Colors& colors) {
    colors.background = jsonString(value, "background", colors.background);
    colors.textPrimary = jsonString(value, "text_primary", colors.textPrimary);
    colors.textMuted = jsonString(value, "text_muted", colors.textMuted);
    colors.accentPrimary = jsonString(value, "accent_primary", colors.accentPrimary);
    colors.accentSecondary = jsonString(value, "accent_secondary", colors.accentSecondary);
    colors.warning = jsonString(value, "warning", colors.warning);
    colors.error = jsonString(value, "error", colors.error);
    colors.backdrop = jsonString(value, "backdrop", colors.backdrop);

    if (const nlohmann::json* border = jsonValue(value, "border"); border != nullptr && border->is_object()) {
      colors.borderFocused = jsonString(*border, "focused", colors.borderFocused);
      colors.borderUnfocused = jsonString(*border, "unfocused", colors.borderUnfocused);
    }
  }

  bool jsonBool(const nlohmann::json& value, std::string_view key, bool fallback) {
    const auto it = value.find(std::string(key));
    return it == value.end() || !it->is_boolean() ? fallback : it->get<bool>();
  }

  void parseGeneral(const nlohmann::json& value, umbriel::General& general) {
    if (const auto modKey = value.find("mod_key"); modKey != value.end() && modKey->is_string()) {
      general.modKey = modKey->get<std::string>();
    }
    general.xwayland = jsonBool(value, "xwayland", general.xwayland);
    general.xwaylandNativeResolution =
        jsonBool(value, "xwayland_native_resolution", general.xwaylandNativeResolution);
    general.xwaylandXsettings = jsonBool(value, "xwayland_xsettings", general.xwaylandXsettings);
    general.nvidiaSyncWorkaround = jsonBool(value, "nvidia_sync_workaround", general.nvidiaSyncWorkaround);
    general.showCheatsheet = jsonBool(value, "show_cheatsheet", general.showCheatsheet);
    general.focusOnActivate = jsonBool(value, "focus_on_activate", general.focusOnActivate);
    general.attachModalDialogs = jsonBool(value, "attach_modal_dialogs", general.attachModalDialogs);
    general.honorRestoredMaximize = jsonBool(value, "honor_restored_maximize", general.honorRestoredMaximize);
    general.xwaylandPrimaryOutput =
        jsonString(value, "xwayland_primary_output", general.xwaylandPrimaryOutput);

    if (const nlohmann::json* autostart = jsonValue(value, "autostart"); autostart != nullptr && autostart->is_array()) {
      general.autostart.clear();
      for (const nlohmann::json& entry : *autostart) {
        if (entry.is_string()) {
          general.autostart.push_back(entry.get<std::string>());
        }
      }
    }
  }

  void parseCursor(const nlohmann::json& value, umbriel::Cursor& cursor) {
    cursor.theme = jsonString(value, "theme", cursor.theme);
    if (const auto size = value.find("size"); size != value.end() && size->is_number_integer()) {
      cursor.size = size->get<int>();
    }
  }

  std::string formatRefresh(int refreshMhz) {
    if (refreshMhz <= 0) {
      return {};
    }
    std::string value = std::format("{:.3F}", static_cast<double>(refreshMhz) / 1000.0);
    while (!value.empty() && value.back() == '0') {
      value.pop_back();
    }
    if (!value.empty() && value.back() == '.') {
      value.pop_back();
    }
    return value;
  }

  std::string formatModeText(int width, int height, int refreshMhz) {
    if (width <= 0 || height <= 0) {
      return {};
    }
    const std::string refresh = formatRefresh(refreshMhz);
    return refresh.empty() ? std::format("{}x{}", width, height)
                           : std::format("{}x{}@{}", width, height, refresh);
  }

  void parseOutputs(const nlohmann::json& value, std::vector<umbriel::Output>& outputs) {
    if (!value.is_array()) {
      return;
    }
    for (const nlohmann::json& item : value) {
      if (!item.is_object()) {
        continue;
      }
      umbriel::Output output;
      output.name = jsonString(item, "name");
      output.description = jsonString(item, "description", output.name);
      output.enabled = item.value("enabled", true);
      output.scale = item.value("scale", 1.0);
      output.transform = jsonString(item, "transform", "normal");

      if (const nlohmann::json* size = jsonValue(item, "logical_size"); size != nullptr && size->is_object()) {
        output.width = size->value("width", 0);
        output.height = size->value("height", 0);
      }
      if (const nlohmann::json* position = jsonValue(item, "position"); position != nullptr && position->is_object()) {
        output.x = position->value("x", 0);
        output.y = position->value("y", 0);
      }

      if (const nlohmann::json* modes = jsonValue(item, "modes"); modes != nullptr && modes->is_array()) {
        for (const nlohmann::json& mode : *modes) {
          if (!mode.is_object()) {
            continue;
          }
          umbriel::OutputMode parsed;
          parsed.width = mode.value("width", 0);
          parsed.height = mode.value("height", 0);
          parsed.refreshMhz = mode.value("refresh_mhz", 0);
          parsed.current = mode.value("current", false);
          parsed.preferred = mode.value("preferred", false);
          if (parsed.width > 0 && parsed.height > 0) {
            output.modes.push_back(parsed);
          }
        }
        const auto current = std::ranges::find_if(output.modes, [](const umbriel::OutputMode& mode) {
          return mode.current;
        });
        if (current != output.modes.end()) {
          output.mode = formatModeText(current->width, current->height, current->refreshMhz);
          output.width = current->width;
          output.height = current->height;
        }
      }
      if (output.mode.empty() && output.width > 0 && output.height > 0) {
        output.mode = formatModeText(output.width, output.height, 0);
      }
      outputs.push_back(std::move(output));
    }
  }

} // namespace

namespace umbriel {

  std::filesystem::path configDirectory() {
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg != nullptr && xdg[0] != '\0') {
      return std::filesystem::path(xdg) / "umbriel";
    }
    if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
      return std::filesystem::path(home) / ".config" / "umbriel";
    }
    return std::filesystem::path(".") / ".config" / "umbriel";
  }

  std::filesystem::path defaultConfigPath() {
    return configDirectory() / "config.toml";
  }

  std::string formatOutputMode(int width, int height, int refreshMhz) {
    return formatModeText(width, height, refreshMhz);
  }

  std::filesystem::path managedConfigPath() {
    return configDirectory() / managedFileName();
  }

  bool includePresent(const std::filesystem::path& configPath, std::string_view fileName) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(configPath, ec) || ec) {
      return false;
    }
    try {
      const toml::table document = toml::parse_file(configPath.string());
      const toml::node* include = document.get("include");
      if (include == nullptr || !include->is_table()) {
        return false;
      }
      const toml::node* optional = include->as_table()->get("optional");
      if (optional == nullptr || !optional->is_table()) {
        return false;
      }
      const toml::node* files = optional->as_table()->get("files");
      if (files == nullptr || !files->is_array()) {
        return false;
      }
      for (const toml::node& entry : *files->as_array()) {
        const auto value = entry.value<std::string>();
        if (value.has_value() && *value == fileName) {
          return true;
        }
      }
    } catch (const toml::parse_error&) {
      return false;
    }
    return false;
  }

  State query(const std::filesystem::path& configPath) {
    State state;
    state.configPath = configPath;
    state.managedPath = configPath.parent_path() / managedFileName();
    std::error_code ec;
    state.managedExists = std::filesystem::is_regular_file(state.managedPath, ec) && !ec;
    state.includePresent = includePresent(state.configPath, managedFileName());

    const command::Result versionResult = command::run({"umbriel", "--version"});
    if (versionResult.ok()) {
      state.umbrielFound = true;
      state.version = trim(versionResult.out);
    }

    const command::Result outputsResult = command::run({"umbriel", "outputs", "--json"});
    if (outputsResult.ok() && !outputsResult.out.empty()) {
      try {
        const nlohmann::json document = nlohmann::json::parse(outputsResult.out);
        if (document.is_array()) {
          parseOutputs(document, state.outputs);
          state.compositorRunning = true;
        }
      } catch (const nlohmann::json::exception&) {
        // Keep the app usable even if the compositor prints a partial response.
      }
    }

    const command::Result generalResult = command::run({"umbriel", "config", "get", "general", "--json"});
    if (generalResult.ok() && !generalResult.out.empty()) {
      try {
        const nlohmann::json document = nlohmann::json::parse(generalResult.out);
        if (const nlohmann::json* value = jsonValue(document, "value"); value != nullptr && value->is_object()) {
          General general;
          parseGeneral(*value, general);
          state.general = std::move(general);
        }
      } catch (const nlohmann::json::exception&) {
      }
    }

    const command::Result colorsResult = command::run({"umbriel", "config", "get", "colors", "--json"});
    if (colorsResult.ok() && !colorsResult.out.empty()) {
      try {
        const nlohmann::json document = nlohmann::json::parse(colorsResult.out);
        if (const nlohmann::json* value = jsonValue(document, "value"); value != nullptr && value->is_object()) {
          Colors colors;
          parseColors(*value, colors);
          state.colors = std::move(colors);
        }
      } catch (const nlohmann::json::exception&) {
        // The fallback palette covers a missing or malformed response.
      }
    }

    const command::Result cursorResult = command::run({"umbriel", "config", "get", "input.cursor", "--json"});
    if (cursorResult.ok() && !cursorResult.out.empty()) {
      try {
        const nlohmann::json document = nlohmann::json::parse(cursorResult.out);
        if (const nlohmann::json* value = jsonValue(document, "value"); value != nullptr && value->is_object()) {
          Cursor cursor;
          parseCursor(*value, cursor);
          state.cursor = std::move(cursor);
        }
      } catch (const nlohmann::json::exception&) {
      }
    }

    return state;
  }

} // namespace umbriel
