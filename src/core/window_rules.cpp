#include "core/window_rules.h"

#include "core/command.h"
#include "core/schema_values.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <regex>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace {

  constexpr std::string_view kRulePrefix = "window_rule[].";

  std::string trim(std::string value) {
    const auto isSpace = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; };
    const auto begin = std::find_if_not(value.begin(), value.end(), isSpace);
    const auto end = std::find_if_not(value.rbegin(), value.rend(), isSpace).base();
    if (begin >= end) {
      return {};
    }
    return std::string(begin, end);
  }

  std::string stringField(const nlohmann::json& object, std::string_view key) {
    const auto found = object.find(std::string(key));
    if (found == object.end() || !found->is_string()) {
      return {};
    }
    return found->get<std::string>();
  }

  bool boolField(const nlohmann::json& object, std::string_view key, bool fallback = false) {
    const auto found = object.find(std::string(key));
    return found != object.end() && found->is_boolean() ? found->get<bool>() : fallback;
  }

  int intField(const nlohmann::json& object, std::string_view key, int fallback = 0) {
    const auto found = object.find(std::string(key));
    return found != object.end() && found->is_number_integer() ? found->get<int>() : fallback;
  }

  const nlohmann::json* field(const nlohmann::json& root, std::string_view path) {
    const nlohmann::json* current = &root;
    std::size_t start = 0;
    while (start <= path.size()) {
      if (!current->is_object()) {
        return nullptr;
      }
      const std::size_t dot = path.find('.', start);
      const std::size_t end = dot == std::string_view::npos ? path.size() : dot;
      const auto found = current->find(std::string(path.substr(start, end - start)));
      if (found == current->end()) {
        return nullptr;
      }
      current = &*found;
      if (dot == std::string_view::npos) {
        break;
      }
      start = dot + 1;
    }
    return current;
  }

  bool knownPath(const schema::Catalog& catalog, std::string_view path) {
    return catalog.find(std::string(kRulePrefix) + std::string(path)) != nullptr;
  }

  void appendJson(toml::array& array, const nlohmann::json& value);

  void insertJson(toml::table& table, const std::string& key, const nlohmann::json& value) {
    if (value.is_object()) {
      table.insert(key, window_rules::jsonToToml(value));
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
      array.push_back(window_rules::jsonToToml(value));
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

  std::string joinStrings(const std::vector<std::string>& values, std::string_view separator) {
    std::string result;
    for (const std::string& value : values) {
      if (!result.empty()) {
        result += separator;
      }
      result += value;
    }
    return result;
  }

  std::string patternText(const nlohmann::json& value) {
    if (value.is_string()) {
      return value.get<std::string>();
    }
    if (value.is_array()) {
      std::vector<std::string> patterns;
      for (const nlohmann::json& item : value) {
        if (item.is_string()) {
          patterns.push_back(item.get<std::string>());
        } else {
          patterns.push_back(item.dump());
        }
      }
      return joinStrings(patterns, ", ");
    }
    return value.dump();
  }

  std::string numberText(double value) {
    std::string text = std::format("{:.4F}", value);
    while (!text.empty() && text.back() == '0') {
      text.pop_back();
    }
    if (!text.empty() && text.back() == '.') {
      text.pop_back();
    }
    return text;
  }

  std::string groupFor(std::string_view key) {
    if (key.starts_with("match.")) {
      return "Match";
    }
    if (key.starts_with("default_")) {
      return "Opening";
    }
    static constexpr std::string_view kAppearance[] = {
        "opacity", "border_width", "outer_border_width", "border_effect", "border_effect_unfocused",
        "corner_radius", "blur", "blur_ignore_alpha", "blur_optimized", "blur_popups", "shadow",
        "dim_behind", "title_bar", "title_bar_buttons", "window_effect", "background_render",
    };
    if (std::ranges::find(kAppearance, key) != std::end(kAppearance)) {
      return "Live appearance";
    }
    static constexpr std::string_view kBehavior[] = {
        "allow_shortcuts_inhibit", "attach_to_parent", "block_capture", "confine_pointer",
        "focus_on_activate", "tearing", "vrr", "hdr", "touchpad_scroll_factor",
    };
    if (std::ranges::find(kBehavior, key) != std::end(kBehavior)) {
      return "Live behavior";
    }
    return "Other";
  }

  schema_meta::FieldMeta curatedMeta(std::string_view path) {
    static const std::unordered_map<std::string, schema_meta::FieldMeta> kMeta{
        {"match.app_id",
         {.label = "Application ID", .unit = "", .description = "ECMAScript regex matched against app_id."}},
        {"match.title", {.label = "Title", .unit = "", .description = "ECMAScript regex matched against the title."}},
        {"match.xdg_tag",
         {.label = "XDG tag", .unit = "", .description = "ECMAScript regex matched against the XDG tag."}},
        {"match.content_type",
         {.label = "Content type", .unit = "", .description = "Match windows by declared content type."}},
        {"match.output",
         {.label = "Output", .unit = "", .description = "ECMAScript regex matched against the output name."}},
        {"match.layout", {.label = "Layout", .unit = "", .description = "Match windows using these layouts."}},
        {"match.is_dialog",
         {.label = "Dialog", .unit = "", .description = "Match windows that are dialogs."}},
        {"match.is_focused",
         {.label = "Focused", .unit = "", .description = "Match the focused window."}},
        {"match.is_floating",
         {.label = "Floating", .unit = "", .description = "Match floating windows."}},
        {"match.is_maximized",
         {.label = "Maximized", .unit = "", .description = "Match maximized windows."}},
        {"match.is_pinned", {.label = "Pinned", .unit = "", .description = "Match pinned windows."}},
        {"default_floating",
         {.label = "Floating", .unit = "", .description = "Open matching windows floating."}},
        {"default_floating_size_px.width",
         {.label = "Floating width (pixels)", .unit = "px", .description = "Initial floating width in pixels."}},
        {"default_floating_size_px.height",
         {.label = "Floating height (pixels)", .unit = "px", .description = "Initial floating height in pixels."}},
        {"default_floating_size.width",
         {.label = "Floating width (fraction)", .unit = "", .description = "Initial floating width as a fraction."}},
        {"default_floating_size.height",
         {.label = "Floating height (fraction)", .unit = "", .description = "Initial floating height as a fraction."}},
        {"default_size",
         {.label = "Floating size (pixels)", .unit = "px", .description = "Initial floating size in pixels."}},
        {"default_width",
         {.label = "Floating width (fraction)", .unit = "", .description = "Initial floating width."}},
        {"default_height",
         {.label = "Floating height (fraction)", .unit = "", .description = "Initial floating height."}},
        {"default_position.x",
         {.label = "Position X", .unit = "px", .description = "Initial X offset within the usable area."}},
        {"default_position.y",
         {.label = "Position Y", .unit = "px", .description = "Initial Y offset within the usable area."}},
        {"default_position.anchor",
         {.label = "Position anchor", .unit = "", .description = "Anchor used with the initial position."}},
        {"default_workspace",
         {.label = "Workspace", .unit = "", .description = "Workspace index or name opened on this output."}},
        {"default_output",
         {.label = "Output", .unit = "", .description = "Output that receives the window."}},
        {"default_fullscreen",
         {.label = "Fullscreen", .unit = "", .description = "Open matching windows fullscreen."}},
        {"default_maximize",
         {.label = "Maximize", .unit = "", .description = "Open matching windows maximized."}},
        {"default_maximize_to_edges",
         {.label = "Maximize to edges", .unit = "", .description = "Maximize with no gaps."}},
        {"default_pinned",
         {.label = "Pinned", .unit = "", .description = "Open matching windows pinned."}},
        {"default_focused",
         {.label = "Focused", .unit = "", .description = "Give the window focus when it opens."}},
        {"default_scratchpad",
         {.label = "Scratchpad", .unit = "", .description = "Place the window in a scratchpad."}},
        {"default_column_display",
         {.label = "Column display", .unit = "", .description = "Normal or tabbed column presentation."}},
        {"default_scrolling_extent",
         {.label = "Scrolling extent (fraction)", .unit = "", .description = "Scrolling extent as a fraction."}},
        {"default_scrolling_extent_px",
         {.label = "Scrolling extent (pixels)", .unit = "px", .description = "Scrolling extent in pixels."}},
        {"opacity", {.label = "Opacity", .unit = "", .description = "Window opacity."}},
        {"border_width", {.label = "Border width", .unit = "px", .description = "Focused border width."}},
        {"outer_border_width",
         {.label = "Outer border width", .unit = "px", .description = "Outer border width."}},
        {"corner_radius", {.label = "Corner radius", .unit = "px", .description = "Window corner radius."}},
        {"blur", {.label = "Blur", .unit = "", .description = "Enable background blur."}},
        {"shadow", {.label = "Shadow", .unit = "", .description = "Enable the window shadow."}},
        {"dim_behind", {.label = "Dim behind", .unit = "", .description = "Dim the area behind the window."}},
        {"title_bar", {.label = "Title bar", .unit = "", .description = "Title bar behavior."}},
        {"title_bar_buttons",
         {.label = "Title bar buttons", .unit = "", .description = "Buttons shown in the title bar."}},
        {"focus_on_activate",
         {.label = "Focus on activate", .unit = "", .description = "Allow activation requests to focus the window."}},
        {"allow_shortcuts_inhibit",
         {.label = "Allow shortcuts inhibit", .unit = "",
          .description = "Allow clients to inhibit compositor shortcuts."}},
        {"block_capture", {.label = "Block capture", .unit = "", .description = "Exclude the window from capture."}},
        {"confine_pointer", {.label = "Confine pointer", .unit = "", .description = "Confine the pointer to the window."}},
        {"tearing", {.label = "Tearing", .unit = "", .description = "Allow tearing for the window."}},
        {"vrr", {.label = "VRR", .unit = "", .description = "Variable refresh rate policy."}},
        {"hdr", {.label = "HDR", .unit = "", .description = "HDR policy."}},
    };
    const auto found = kMeta.find(std::string(path));
    return found == kMeta.end() ? schema_meta::FieldMeta{} : found->second;
  }

  void collectUnknownPaths(
      const nlohmann::json& value, const std::string& path, const schema::Catalog& catalog,
      std::optional<std::string>& error
  ) {
    if (error.has_value() || !value.is_object()) {
      return;
    }
    for (auto it = value.begin(); it != value.end(); ++it) {
      const std::string child = path.empty() ? it.key() : path + "." + it.key();
      if (!knownPath(catalog, child)) {
        error = "Unknown window rule key: window_rule[]." + child;
        return;
      }
      collectUnknownPaths(it.value(), child, catalog, error);
    }
  }

  bool geometryEligible(const window_rules::WindowInfo& window) {
    return window.floating && !window.fullscreen && !window.maximized && !window.maximizedToEdges
        && window.w > 0 && window.h > 0;
  }

} // namespace

namespace window_rules {

  State parseEffective(std::string_view json) {
    State state;
    try {
      const nlohmann::json document = nlohmann::json::parse(json);
      const nlohmann::json* value = &document;
      if (document.is_object()) {
        const auto found = document.find("value");
        if (found == document.end()) {
          state.error = "window configuration does not contain a value array";
          return state;
        }
        value = &*found;
      }
      if (!value->is_array()) {
        state.error = "window configuration value is not an array";
        return state;
      }
      for (const nlohmann::json& entry : *value) {
        if (entry.is_object()) {
          state.effective.push_back(entry);
        }
      }
    } catch (const nlohmann::json::exception& error) {
      state.error = std::string("could not parse window rules: ") + error.what();
    }
    return state;
  }

  State load(const settings::Store& store) {
    State state;
    const auto readRules = [](const settings::Store& source, std::vector<nlohmann::json>& output) {
      if (const toml::array* array = source.getArray("window_rule")) {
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
        command::run({"umbriel", "config", "get", "window_rule", "--json"}, std::chrono::seconds(10));
    if (!result.ok()) {
      state.error = trim(result.err);
      if (state.error.empty()) {
        state.error = trim(result.out);
      }
      if (state.error.empty()) {
        state.error = "could not read the effective window rules";
      }
      if (schema_values::isMissingSectionError("window_rule", state.error)) {
        state.error.clear();
      }
      return state;
    }

    State effective = parseEffective(result.out);
    state.effective = std::move(effective.effective);
    state.error = std::move(effective.error);
    return state;
  }

  std::string fingerprint(const nlohmann::json& rule) {
    return rule.is_object() ? rule.dump() : std::string{};
  }

  Classification classifyEffective(const State& state) {
    Classification classification;
    classification.origins.resize(state.effective.size(), Origin::Inherited);

    std::vector<bool> managedUsed(state.managed.size(), false);
    std::vector<bool> savedUsed(state.savedManaged.size(), false);
    for (std::size_t index = 0; index < state.effective.size(); ++index) {
      const std::string key = fingerprint(state.effective[index]);
      if (key.empty()) {
        ++classification.inheritedCount;
        continue;
      }
      bool matched = false;
      for (std::size_t managed = 0; managed < state.managed.size(); ++managed) {
        if (!managedUsed[managed] && fingerprint(state.managed[managed]) == key) {
          managedUsed[managed] = true;
          classification.origins[index] = Origin::Managed;
          matched = true;
          break;
        }
      }
      if (matched) {
        continue;
      }
      for (std::size_t saved = 0; saved < state.savedManaged.size(); ++saved) {
        if (!savedUsed[saved] && fingerprint(state.savedManaged[saved]) == key) {
          savedUsed[saved] = true;
          classification.origins[index] = Origin::SavedManaged;
          matched = true;
          break;
        }
      }
      if (!matched) {
        ++classification.inheritedCount;
      }
    }
    return classification;
  }

  bool hasSelectors(const nlohmann::json& rule) {
    const nlohmann::json* match = field(rule, "match");
    if (match == nullptr || !match->is_object()) {
      return false;
    }
    for (auto it = match->begin(); it != match->end(); ++it) {
      if (it.value().is_null()) {
        continue;
      }
      if (it.value().is_string() && it.value().get<std::string>().empty()) {
        continue;
      }
      if (it.value().is_array() && it.value().empty()) {
        continue;
      }
      if (it.key() == "content_type" && it.value().is_string()
          && it.value().get<std::string>() == "none") {
        continue;
      }
      return true;
    }
    return false;
  }

  std::string ruleSummary(const nlohmann::json& rule) {
    std::vector<std::string> parts;
    const nlohmann::json* match = field(rule, "match");
    if (match != nullptr && match->is_object()) {
      for (const std::string_view key : {"app_id", "title", "xdg_tag", "output"}) {
        const nlohmann::json* value = field(*match, key);
        if (value != nullptr) {
          const std::string text = patternText(*value);
          if (!text.empty()) {
            parts.push_back(std::string(key) + " " + text);
          }
        }
      }
      if (const nlohmann::json* content = field(*match, "content_type");
          content != nullptr && content->is_string()
          && !content->get<std::string>().empty() && content->get<std::string>() != "none") {
        parts.push_back("content " + content->get<std::string>());
      }
      if (const nlohmann::json* layout = field(*match, "layout"); layout != nullptr) {
        parts.push_back("layout " + patternText(*layout));
      }
      for (const std::string_view key :
           {"is_dialog", "is_focused", "is_floating", "is_maximized", "is_maximized_to_edges",
            "is_pinned", "is_scratchpad", "is_alone", "is_only_window", "is_cast_target",
            "at_startup"}) {
        if (const nlohmann::json* value = field(*match, key); value != nullptr && value->is_boolean()) {
          std::string label(key);
          for (char& c : label) {
            if (c == '_') {
              c = ' ';
            }
          }
          if (!value->get<bool>()) {
            label = "not " + label;
          }
          parts.push_back(std::move(label));
        }
      }
    }

    const auto addSize = [&parts, &rule]() {
      if (const nlohmann::json* size = field(rule, "default_floating_size_px");
          size != nullptr && size->is_object()) {
        const nlohmann::json* width = field(*size, "width");
        const nlohmann::json* height = field(*size, "height");
        if (width != nullptr && height != nullptr && width->is_number() && height->is_number()) {
          parts.push_back(width->dump() + "×" + height->dump() + " px");
          return true;
        }
      }
      if (const nlohmann::json* size = field(rule, "default_size");
          size != nullptr && size->is_array() && size->size() >= 2) {
        parts.push_back((*size)[0].dump() + "×" + (*size)[1].dump() + " px");
        return true;
      }
      if (const nlohmann::json* width = field(rule, "default_width");
          width != nullptr && width->is_number()) {
        const nlohmann::json* height = field(rule, "default_height");
        if (height != nullptr && height->is_number()) {
          parts.push_back(width->dump() + "×" + height->dump());
          return true;
        }
      }
      if (const nlohmann::json* size = field(rule, "default_floating_size");
          size != nullptr && size->is_object()) {
        const nlohmann::json* width = field(*size, "width");
        const nlohmann::json* height = field(*size, "height");
        if (width != nullptr && height != nullptr && width->is_number() && height->is_number()) {
          parts.push_back(
              numberText(width->get<double>() * 100.0) + "%×"
              + numberText(height->get<double>() * 100.0) + "%"
          );
          return true;
        }
      }
      return false;
    };
    addSize();
    if (const nlohmann::json* position = field(rule, "default_position");
        position != nullptr && position->is_object()) {
      const nlohmann::json* x = field(*position, "x");
      const nlohmann::json* y = field(*position, "y");
      if (x != nullptr && y != nullptr && x->is_number_integer() && y->is_number_integer()) {
        std::string text = "at " + std::to_string(x->get<int>()) + "," + std::to_string(y->get<int>());
        if (const nlohmann::json* anchor = field(*position, "anchor");
            anchor != nullptr && anchor->is_string()
            && anchor->get<std::string>() != "top_left") {
          text += " (" + anchor->get<std::string>() + ")";
        }
        parts.push_back(std::move(text));
      }
    }
    if (const nlohmann::json* floating = field(rule, "default_floating");
        floating != nullptr && floating->is_boolean()) {
      parts.push_back(floating->get<bool>() ? "floating" : "not floating");
    }
    if (const nlohmann::json* workspace = field(rule, "default_workspace"); workspace != nullptr) {
      if (workspace->is_string()) {
        parts.push_back("workspace " + workspace->get<std::string>());
      } else if (workspace->is_number_integer()) {
        parts.push_back("workspace " + std::to_string(workspace->get<std::int64_t>()));
      }
    }
    for (const std::string_view key : {"default_fullscreen", "default_maximize", "default_pinned"}) {
      if (const nlohmann::json* value = field(rule, key); value != nullptr && value->is_boolean()
          && value->get<bool>()) {
        std::string label(key);
        label = label.substr(std::string_view("default_").size());
        std::ranges::replace(label, '_', ' ');
        parts.push_back(std::move(label));
      }
    }
    if (const nlohmann::json* opacity = field(rule, "opacity"); opacity != nullptr && opacity->is_number()) {
      parts.push_back("opacity " + numberText(opacity->get<double>()));
    }
    if (const nlohmann::json* border = field(rule, "border_width");
        border != nullptr && border->is_number_integer()) {
      parts.push_back("border " + std::to_string(border->get<int>()) + " px");
    }
    if (const nlohmann::json* radius = field(rule, "corner_radius");
        radius != nullptr && radius->is_number_integer()) {
      parts.push_back("radius " + std::to_string(radius->get<int>()));
    }
    for (const std::string_view key : {"blur", "shadow"}) {
      if (const nlohmann::json* value = field(rule, key); value != nullptr && value->is_boolean()
          && value->get<bool>()) {
        parts.push_back(std::string(key));
      }
    }

    if (!rule.is_object()) {
      return {};
    }
    if (parts.empty()) {
      return hasSelectors(rule) ? std::string("No properties") : std::string("Matches all windows");
    }
    if (!hasSelectors(rule)) {
      parts.insert(parts.begin(), "Matches all windows");
    }
    return joinStrings(parts, " · ");
  }

  std::string regexEscape(std::string_view value) {
    static constexpr std::string_view kSpecial = R"(\^$.|?*+()[]{})";
    std::string escaped;
    escaped.reserve(value.size() * 2);
    for (const char c : value) {
      if (kSpecial.find(c) != std::string_view::npos) {
        escaped.push_back('\\');
      }
      escaped.push_back(c);
    }
    return escaped;
  }

  std::string exactRegex(std::string_view value) {
    return "^" + regexEscape(value) + "$";
  }

  std::optional<std::string> validatePatterns(const nlohmann::json& rule) {
    const nlohmann::json* match = field(rule, "match");
    if (match == nullptr || !match->is_object()) {
      return std::nullopt;
    }
    for (const std::string_view key : {"app_id", "title", "xdg_tag", "output"}) {
      const nlohmann::json* value = field(*match, key);
      if (value == nullptr) {
        continue;
      }
      std::vector<std::string> patterns;
      if (value->is_string()) {
        patterns.push_back(value->get<std::string>());
      } else if (value->is_array()) {
        for (const nlohmann::json& item : *value) {
          if (!item.is_string()) {
            return "Window rule pattern " + std::string(key) + " must be a string or an array of strings.";
          }
          patterns.push_back(item.get<std::string>());
        }
      } else {
        return "Window rule pattern " + std::string(key) + " must be a string or an array of strings.";
      }
      for (const std::string& pattern : patterns) {
        if (pattern.empty()) {
          continue;
        }
        try {
          std::regex compiled(pattern, std::regex::ECMAScript);
          (void)compiled;
        } catch (const std::regex_error& error) {
          return "Invalid regex for match." + std::string(key) + ": " + error.what();
        }
      }
    }
    return std::nullopt;
  }

  void pruneEmpty(nlohmann::json& rule) {
    if (!rule.is_object()) {
      return;
    }
    const auto pruneContainer = [](nlohmann::json& container, bool removeEmptyArrays) {
      if (!container.is_object()) {
        return;
      }
      for (auto it = container.begin(); it != container.end();) {
        if (it.value().is_null()
            || (it.value().is_string() && it.value().get<std::string>().empty())
            || (it.value().is_object() && it.value().empty())
            || (removeEmptyArrays && it.value().is_array() && it.value().empty())) {
          it = container.erase(it);
        } else {
          ++it;
        }
      }
    };
    if (auto it = rule.find("match"); it != rule.end()) {
      pruneContainer(*it, true);
      if (it->empty()) {
        rule.erase(it);
      }
    }
    if (auto it = rule.find("default_position"); it != rule.end()) {
      pruneContainer(*it, true);
      if (it->empty()) {
        rule.erase(it);
      }
    }
    for (const std::string_view key : {"default_floating_size", "default_floating_size_px", "default_size"}) {
      if (auto it = rule.find(std::string(key)); it != rule.end()) {
        if ((it->is_object() || it->is_array()) && it->empty()) {
          rule.erase(it);
        }
      }
    }
    for (auto it = rule.begin(); it != rule.end();) {
      if (it.value().is_null()) {
        it = rule.erase(it);
      } else {
        ++it;
      }
    }
  }

  std::optional<std::string> validateRule(
      const nlohmann::json& rule, const schema::Catalog& catalog
  ) {
    if (!rule.is_object()) {
      return "Window rule is not a valid object.";
    }
    nlohmann::json cleaned = rule;
    pruneEmpty(cleaned);
    if (cleaned.empty()) {
      return "Add a match selector or at least one window property.";
    }
    std::optional<std::string> unknown;
    collectUnknownPaths(cleaned, {}, catalog, unknown);
    if (unknown.has_value()) {
      return unknown;
    }
    if (const nlohmann::json* position = field(cleaned, "default_position");
        position != nullptr && position->is_object()) {
      const nlohmann::json* x = field(*position, "x");
      const nlohmann::json* y = field(*position, "y");
      if ((x == nullptr) != (y == nullptr)) {
        return "Set both default_position.x and default_position.y, or clear the position.";
      }
    }
    if (const std::optional<std::string> patternError = validatePatterns(cleaned);
        patternError.has_value()) {
      return patternError;
    }
    if (!hasSelectors(cleaned) && cleaned.size() <= (cleaned.contains("match") ? 1U : 0U)) {
      return "Add a match selector or at least one window property.";
    }
    return std::nullopt;
  }

  std::vector<RuleField> fieldCatalog(const schema::Catalog& catalog) {
    std::vector<RuleField> fields;
    for (const schema::Option& option : catalog.options) {
      if (!option.path.starts_with(kRulePrefix)) {
        continue;
      }
      if (schema::isContainer(option.kind)
          || option.kind == schema::Kind::Color || option.kind == schema::Kind::Unknown
          || option.format == "color") {
        continue;
      }
      RuleField entry;
      entry.key = option.path.substr(kRulePrefix.size());
      if (entry.key.empty()) {
        continue;
      }
      entry.path = option.path;
      entry.group = groupFor(entry.key);
      entry.option = option;
      entry.option.hasDefault = false;
      entry.option.defaultValue = nlohmann::json();
      entry.meta = curatedMeta(entry.key);
      if (entry.meta.label.empty()) {
        entry.meta = schema_meta::autoMeta(option.path);
      }
      fields.push_back(std::move(entry));
    }
    return fields;
  }

  GeometryKeys geometryKeys(const schema::Catalog& catalog) {
    GeometryKeys keys;
    const auto has = [&catalog](std::string_view key) {
      return catalog.find(std::string(kRulePrefix) + std::string(key)) != nullptr;
    };
    if (has("default_floating_size_px.width") && has("default_floating_size_px.height")) {
      keys.pixelTable = "default_floating_size_px";
    }
    if (has("default_floating_size.width") && has("default_floating_size.height")) {
      keys.fractionTable = "default_floating_size";
    }
    if (const schema::Option* size = catalog.find(std::string(kRulePrefix) + "default_size");
        size != nullptr
        && (size->kind == schema::Kind::IntArray || size->kind == schema::Kind::FloatArray)) {
      keys.sizeArray = "default_size";
    }
    if (has("default_width") && has("default_height")) {
      keys.widthScalar = "default_width";
      keys.heightScalar = "default_height";
      const schema::Option* width = catalog.find(std::string(kRulePrefix) + "default_width");
      const schema::Option* height = catalog.find(std::string(kRulePrefix) + "default_height");
      keys.scalarFraction = width != nullptr && height != nullptr
          && width->kind == schema::Kind::Float && height->kind == schema::Kind::Float
          && (!width->max.has_value() || *width->max <= 1.0)
          && (!height->max.has_value() || *height->max <= 1.0);
    }
    if (has("default_position.x") && has("default_position.y")) {
      keys.positionTable = "default_position";
    }
    return keys;
  }

  WindowList parseWindowList(std::string_view json) {
    WindowList list;
    try {
      const nlohmann::json document = nlohmann::json::parse(json);
      const nlohmann::json* value = &document;
      if (document.is_object()) {
        const auto found = document.find("value");
        if (found == document.end()) {
          list.error = "window output does not contain a value array";
          return list;
        }
        value = &*found;
      }
      if (!value->is_array()) {
        list.error = "window output value is not an array";
        return list;
      }
      for (const nlohmann::json& entry : *value) {
        if (!entry.is_object()) {
          continue;
        }
        WindowInfo window;
        window.id = stringField(entry, "id");
        window.appId = stringField(entry, "app_id");
        window.title = stringField(entry, "title");
        window.xdgTag = stringField(entry, "xdg_tag");
        window.contentType = stringField(entry, "content_type");
        window.floating = boolField(entry, "floating");
        window.focused = boolField(entry, "focused");
        window.fullscreen = boolField(entry, "fullscreen");
        window.maximized = boolField(entry, "maximized");
        window.maximizedToEdges = boolField(entry, "maximized_to_edges");
        window.pinned = boolField(entry, "pinned");
        window.parent = stringField(entry, "parent");
        window.output = stringField(entry, "output");
        window.workspace = stringField(entry, "workspace");
        window.x = intField(entry, "x");
        window.y = intField(entry, "y");
        window.w = intField(entry, "w");
        window.h = intField(entry, "h");
        window.pid = intField(entry, "pid");
        window.visible = boolField(entry, "visible", true);
        window.xwayland = boolField(entry, "xwayland");
        list.windows.push_back(std::move(window));
      }
    } catch (const nlohmann::json::exception& error) {
      list.error = std::string("could not parse windows: ") + error.what();
    }
    return list;
  }

  WindowList listWindows() {
    const command::Result result =
        command::run({"umbriel", "windows", "--json"}, std::chrono::seconds(5));
    if (!result.ok()) {
      WindowList list;
      list.error = trim(result.err);
      if (list.error.empty()) {
        list.error = trim(result.out);
      }
      if (list.error.empty()) {
        list.error = "could not read the window list";
      }
      return list;
    }
    return parseWindowList(result.out);
  }

  std::unordered_map<std::string, UsableArea> parseUsableAreas(std::string_view text) {
    std::unordered_map<std::string, UsableArea> areas;
    std::istringstream stream{std::string(text)};
    std::string line;
    std::string currentOutput;
    while (std::getline(stream, line)) {
      if (line.empty()) {
        continue;
      }
      if (line.front() != ' ' && line.front() != '\t') {
        const std::size_t end = line.find_first_of(" \t\"");
        currentOutput = line.substr(0, end);
        continue;
      }
      const std::size_t label = line.find("Usable area:");
      if (label == std::string::npos || currentOutput.empty()) {
        continue;
      }
      std::istringstream values(line.substr(label + std::string("Usable area:").size()));
      int width = 0;
      int height = 0;
      int x = 0;
      int y = 0;
      char separator = '\0';
      if (values >> width >> separator >> height >> x >> y && separator == 'x') {
        areas.insert_or_assign(
            currentOutput, UsableArea{.width = width, .height = height, .x = x, .y = y}
        );
      }
    }
    return areas;
  }

  std::unordered_map<std::string, UsableArea> listUsableAreas() {
    const command::Result result = command::run({"umbriel", "outputs"}, std::chrono::seconds(10));
    if (!result.ok()) {
      return {};
    }
    return parseUsableAreas(result.out);
  }

  nlohmann::json detectRule(
      const WindowInfo& window, const std::optional<UsableArea>& usableArea,
      const schema::Catalog& catalog, const CaptureOptions& options
  ) {
    nlohmann::json rule = nlohmann::json::object();
    const auto setMatch = [&rule](std::string_view key, nlohmann::json value) {
      nlohmann::json& match = rule["match"];
      if (!match.is_object()) {
        match = nlohmann::json::object();
      }
      match[std::string(key)] = std::move(value);
    };

    if (options.appId) {
      if (!window.appId.empty()) {
        setMatch("app_id", exactRegex(window.appId));
      } else if (!window.title.empty()) {
        setMatch("title", exactRegex(window.title));
      }
    }
    if (options.title && !window.title.empty()) {
      setMatch("title", exactRegex(window.title));
    }
    if (options.tag && !window.xdgTag.empty()) {
      setMatch("xdg_tag", exactRegex(window.xdgTag));
    }
    if (options.contentType && !window.contentType.empty() && window.contentType != "none") {
      setMatch("content_type", window.contentType);
    }
    if (options.output && !window.output.empty()) {
      setMatch("output", exactRegex(window.output));
    }
    if (options.dialog && !window.parent.empty()) {
      setMatch("is_dialog", true);
    }

    if (options.forceFloating) {
      rule["default_floating"] = true;
    }

    const GeometryKeys keys = geometryKeys(catalog);
    const auto numericValue = [&catalog](const std::string& key, int value) -> nlohmann::json {
      const schema::Option* option = catalog.find(std::string(kRulePrefix) + key);
      if (option != nullptr && option->kind == schema::Kind::Float) {
        return static_cast<double>(value);
      }
      return value;
    };
    if (options.size && geometryEligible(window) && keys.hasSize()) {
      if (!keys.pixelTable.empty()) {
        rule[keys.pixelTable] = {
            {"width", numericValue(keys.pixelTable + ".width", window.w)},
            {"height", numericValue(keys.pixelTable + ".height", window.h)},
        };
      } else if (!keys.sizeArray.empty()) {
        const schema::Option* size = catalog.find(std::string(kRulePrefix) + keys.sizeArray);
        nlohmann::json pair = nlohmann::json::array();
        if (size != nullptr && size->kind == schema::Kind::FloatArray) {
          pair.push_back(static_cast<double>(window.w));
          pair.push_back(static_cast<double>(window.h));
        } else {
          pair.push_back(window.w);
          pair.push_back(window.h);
        }
        rule[keys.sizeArray] = std::move(pair);
      } else if (!keys.widthScalar.empty() && !keys.heightScalar.empty()) {
        if (keys.scalarFraction) {
          if (usableArea.has_value() && usableArea->width > 0 && usableArea->height > 0) {
            const double width = std::round(
                static_cast<double>(window.w) / static_cast<double>(usableArea->width) * 10000.0
            ) / 10000.0;
            const double height = std::round(
                static_cast<double>(window.h) / static_cast<double>(usableArea->height) * 10000.0
            ) / 10000.0;
            rule[keys.widthScalar] = width;
            rule[keys.heightScalar] = height;
          }
        } else {
          rule[keys.widthScalar] = numericValue(keys.widthScalar, window.w);
          rule[keys.heightScalar] = numericValue(keys.heightScalar, window.h);
        }
      } else if (!keys.fractionTable.empty() && usableArea.has_value() && usableArea->width > 0
                 && usableArea->height > 0) {
        const double width = std::round(
            static_cast<double>(window.w) / static_cast<double>(usableArea->width) * 10000.0
        ) / 10000.0;
        const double height = std::round(
            static_cast<double>(window.h) / static_cast<double>(usableArea->height) * 10000.0
        ) / 10000.0;
        rule[keys.fractionTable] = {{"width", width}, {"height", height}};
      }
    }

    if (options.position && geometryEligible(window) && usableArea.has_value() && keys.hasPosition()) {
      rule[keys.positionTable] = {
          {"x", window.x - usableArea->x},
          {"y", window.y - usableArea->y},
          {"anchor", "top_left"},
      };
    }

    pruneEmpty(rule);
    return rule;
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

  void setManagedRules(settings::Store& store, const std::vector<nlohmann::json>& rules) {
    store.setTableArray("window_rule", toTomlTables(rules));
  }

} // namespace window_rules
