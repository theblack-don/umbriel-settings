#include "core/keybinds.h"

#include "core/command.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <xkbcommon/xkbcommon.h>

namespace {

  constexpr Logger kLog("keybinds");

  struct ActionInfo {
    std::string group;
    std::string description;
  };

  std::string trim(std::string_view text) { return StringUtils::trim(text); }

  bool containsInsensitive(std::string_view haystack, std::string_view needle) {
    return StringUtils::containsInsensitive(haystack, needle);
  }

  std::string fallbackGroup(std::string_view action) {
    if (action == "spawn" || action == "spawn-floating") {
      return "Apps";
    }
    if (action.starts_with("window-") || action.starts_with("column-") || action.starts_with("layout-")) {
      return "Windows & layout";
    }
    if (action.starts_with("workspace-")) {
      return "Workspaces";
    }
    if (action.starts_with("output-")) {
      return "Outputs";
    }
    if (action.starts_with("overview-")) {
      return "Overview";
    }
    if (action.starts_with("scratchpad-")) {
      return "Scratchpad";
    }
    if (action.starts_with("screencast-")) {
      return "Screencasting";
    }
    if (action.starts_with("cheatsheet-") || action.starts_with("config-") || action.starts_with("session-")
        || action.starts_with("shortcuts-") || action.starts_with("keyboard-") || action.starts_with("dpms-")) {
      return "System";
    }
    return "Other";
  }

  std::unordered_map<std::string, ActionInfo> loadActionCatalog() {
    std::unordered_map<std::string, ActionInfo> catalog;
    const command::Result result = command::run({"umbriel", "msg", "--help"}, std::chrono::milliseconds(3000));
    if (!result.ok()) {
      return catalog;
    }

    std::string group = "Other";
    std::size_t start = 0;
    while (start <= result.out.size()) {
      const std::size_t end = result.out.find('\n', start);
      const std::string line = result.out.substr(start, end == std::string::npos ? std::string::npos : end - start);
      start = end == std::string::npos ? result.out.size() + 1 : end + 1;
      if (line.empty()) {
        continue;
      }

      const bool indented = line.front() == ' ' || line.front() == '\t';
      if (!indented) {
        if (line.starts_with("Usage:") || line.starts_with("Send a") || line.starts_with("Available actions")
            || line.starts_with("Arguments follow") || line.starts_with("Run `umbriel")) {
          continue;
        }
        // A group heading is not indented and has no column-style action row.
        if (line.find("  ") == std::string::npos) {
          group = trim(line);
        }
        continue;
      }

      const std::string_view trimmed = StringUtils::trimLeftView(line);
      const std::size_t tokenEnd = trimmed.find_first_of(" \t");
      if (tokenEnd == std::string_view::npos || tokenEnd == 0) {
        continue;
      }
      const std::string action(trimmed.substr(0, tokenEnd));
      const std::size_t separator = line.find("  ", line.find_first_not_of(" \t") + action.size());
      const std::string description = separator == std::string::npos ? std::string{} : trim(line.substr(separator));
      catalog[action] = ActionInfo{.group = group, .description = description};
    }
    return catalog;
  }

  const std::unordered_map<std::string, ActionInfo>& actionCatalog() {
    static const auto catalog = loadActionCatalog();
    return catalog;
  }

  std::optional<std::string> tomlString(const toml::node* node) {
    if (node == nullptr) {
      return std::nullopt;
    }
    return node->value<std::string>();
  }

  bool tomlBool(const toml::node* node, bool fallback) {
    if (node == nullptr) {
      return fallback;
    }
    return node->value<bool>().value_or(fallback);
  }

  void fillFromToml(const toml::node& node, keybinds::Binding& binding) {
    if (node.is_string()) {
      binding.action = node.value<std::string>().value_or("");
      return;
    }
    const toml::table* table = node.as_table();
    if (table == nullptr) {
      return;
    }
    if (const auto action = tomlString(table->get("action")); action.has_value()) {
      binding.action = *action;
    }
    if (const auto release = tomlString(table->get("release")); release.has_value() && !release->empty()) {
      binding.release = *release;
    }
    binding.repeat = tomlBool(table->get("repeat"), true);
    binding.allowWhenLocked = tomlBool(table->get("allow_when_locked"), false);
    binding.allowWhenInhibited = tomlBool(table->get("allow_when_inhibited"), false);
    if (const toml::node* cooldown = table->get("cooldown_ms"); cooldown != nullptr) {
      if (const auto value = cooldown->value<int>(); value.has_value()) {
        binding.cooldownMs = *value;
      }
    }
  }

  void fillFromJson(const nlohmann::json& value, keybinds::Binding& binding) {
    if (value.is_string()) {
      binding.action = value.get<std::string>();
      return;
    }
    if (!value.is_object()) {
      return;
    }
    const auto action = value.find("action");
    if (action != value.end() && action->is_string()) {
      binding.action = action->get<std::string>();
    }
    const auto release = value.find("release");
    if (release != value.end() && release->is_string()) {
      binding.release = release->get<std::string>();
    }
    binding.repeat = value.value("repeat", true);
    binding.allowWhenLocked = value.value("allow_when_locked", false);
    binding.allowWhenInhibited = value.value("allow_when_inhibited", false);
    const auto cooldown = value.find("cooldown_ms");
    if (cooldown != value.end() && cooldown->is_number_integer()) {
      binding.cooldownMs = cooldown->get<int>();
    }
  }

  void finishBinding(keybinds::Binding& binding, std::string_view modKey) {
    const ActionInfo info = [&]() {
      const auto& catalog = actionCatalog();
      const auto it = catalog.find(binding.action);
      if (it != catalog.end()) {
        return it->second;
      }
      if (binding.action.starts_with("spawn ") || binding.action.starts_with("spawn-floating ")) {
        const auto spawn = catalog.find(binding.action.starts_with("spawn-floating") ? "spawn-floating" : "spawn");
        if (spawn != catalog.end()) {
          return spawn->second;
        }
      }
      return ActionInfo{.group = fallbackGroup(binding.action), .description = {}};
    }();

    binding.group = info.group.empty() ? fallbackGroup(binding.action) : info.group;
    binding.description = info.description;
    binding.keyboardEditable = keybinds::parseChord(binding.chord, modKey).has_value();
  }

  // Small helper so the header does not need to expose KeyModifier.
  enum class ModifierToken : std::uint8_t { None, Shift, Ctrl, Alt, Super };

  ModifierToken modifierToken(std::string_view token) {
    if (containsInsensitive(token, "shift")) {
      return ModifierToken::Shift;
    }
    if (containsInsensitive(token, "ctrl") || containsInsensitive(token, "control")) {
      return ModifierToken::Ctrl;
    }
    if (containsInsensitive(token, "alt")) {
      return ModifierToken::Alt;
    }
    if (containsInsensitive(token, "super") || containsInsensitive(token, "logo")
        || containsInsensitive(token, "win") || containsInsensitive(token, "meta")) {
      return ModifierToken::Super;
    }
    return ModifierToken::None;
  }

  std::uint32_t bitFor(ModifierToken token) {
    switch (token) {
    case ModifierToken::Shift:
      return KeyMod::Shift;
    case ModifierToken::Ctrl:
      return KeyMod::Ctrl;
    case ModifierToken::Alt:
      return KeyMod::Alt;
    case ModifierToken::Super:
      return KeyMod::Super;
    case ModifierToken::None:
      return 0;
    }
    return 0;
  }

  std::uint32_t modBitFromConfig(std::string_view modKey) {
    return containsInsensitive(modKey, "alt") ? KeyMod::Alt : KeyMod::Super;
  }

} // namespace

namespace keybinds {

  std::optional<KeyChord> parseChord(std::string_view spec, std::string_view modKey) {
    const std::string trimmed = trim(spec);
    if (trimmed.empty() || trimmed.starts_with("submap[")) {
      return std::nullopt;
    }

    std::vector<std::string_view> tokens;
    std::size_t start = 0;
    while (start <= trimmed.size()) {
      const std::size_t plus = trimmed.find('+', start);
      const std::size_t end = plus == std::string::npos ? trimmed.size() : plus;
      const std::string_view token =
          StringUtils::trimRightView(StringUtils::trimLeftView(std::string_view(trimmed).substr(start, end - start)));
      if (token.empty()) {
        return std::nullopt;
      }
      tokens.push_back(token);
      if (plus == std::string::npos) {
        break;
      }
      start = plus + 1;
    }
    if (tokens.size() < 2) {
      // Bare keys are valid; modifier-only binds are not representable by the
      // recorder, so they are treated as read-only here.
      if (tokens.size() == 1 && modifierToken(tokens.front()) != ModifierToken::None) {
        return std::nullopt;
      }
    }

    std::uint32_t modifiers = 0;
    for (std::size_t i = 0; i + 1 < tokens.size(); ++i) {
      if (containsInsensitive(tokens[i], "mod")) {
        modifiers |= modBitFromConfig(modKey);
        continue;
      }
      const ModifierToken token = modifierToken(tokens[i]);
      if (token == ModifierToken::None) {
        return std::nullopt;
      }
      modifiers |= bitFor(token);
    }

    const std::string_view keyName = tokens.back();
    if (containsInsensitive(keyName, "wheel") || containsInsensitive(keyName, "mous")) {
      return std::nullopt;
    }
    const xkb_keysym_t sym = xkb_keysym_from_name(std::string(keyName).c_str(), XKB_KEYSYM_CASE_INSENSITIVE);
    if (sym == XKB_KEY_NoSymbol) {
      return std::nullopt;
    }

    return KeyChord{
        .sym = static_cast<std::uint32_t>(xkb_keysym_to_lower(sym)),
        .modifiers = modifiers,
    };
  }

  std::string formatChord(const KeyChord& chord, std::string_view /*modKey*/) {
    if (chord.sym == 0) {
      return {};
    }
    std::array<char, 64> buffer{};
    const int length = xkb_keysym_get_name(static_cast<xkb_keysym_t>(chord.sym), buffer.data(), buffer.size());
    if (length <= 0) {
      return {};
    }

    std::string out;
    const auto append = [&out](std::string_view part) {
      if (!out.empty()) {
        out += '+';
      }
      out += part;
    };
    if ((chord.modifiers & KeyMod::Super) != 0) {
      append("Super");
    }
    if ((chord.modifiers & KeyMod::Ctrl) != 0) {
      append("Ctrl");
    }
    if ((chord.modifiers & KeyMod::Alt) != 0) {
      append("Alt");
    }
    if ((chord.modifiers & KeyMod::Shift) != 0) {
      append("Shift");
    }
    std::string keyName(buffer.data(), static_cast<std::size_t>(length));
    if (keyName.size() == 1 && keyName[0] >= 'a' && keyName[0] <= 'z') {
      keyName[0] = static_cast<char>(keyName[0] - ('a' - 'A'));
    }
    append(keyName);
    return out;
  }

  std::string canonicalChord(std::string_view spec, std::string_view modKey) {
    if (const auto chord = parseChord(spec, modKey); chord.has_value()) {
      return formatChord(*chord, modKey);
    }
    return trim(spec);
  }

  ManagedShadow classifyManagedAction(
      const std::vector<Binding>& effective,
      std::string_view managedChord,
      std::string_view managedAction,
      std::string_view modKey
  ) {
    if (managedAction.empty()) {
      return {};
    }
    const auto compare = [managedAction](const Binding& binding) {
      if (binding.action == managedAction) {
        return ManagedShadow{};
      }
      return ManagedShadow{.actionShadowed = true, .activeAction = binding.action};
    };

    for (const Binding& binding : effective) {
      if (binding.chord == managedChord) {
        return compare(binding);
      }
    }

    const std::string canonical = canonicalChord(managedChord, modKey);
    for (const Binding& binding : effective) {
      if (canonicalChord(binding.chord, modKey) == canonical) {
        return compare(binding);
      }
    }
    return {};
  }

  State load(const settings::Store& store, std::string_view modKey) {
    State state;
    const command::Result result =
        command::run({"umbriel", "config", "get", "keybinds", "--json"}, std::chrono::milliseconds(5000));
    if (!result.ok()) {
      state.error = result.err.empty() ? "could not read keybinds from Umbriel" : trim(result.err);
      return state;
    }

    std::unordered_map<std::string, Binding> bindings;
    try {
      const nlohmann::json document = nlohmann::json::parse(result.out);
      const auto value = document.find("value");
      if (value == document.end() || !value->is_object()) {
        state.error = "Umbriel returned an unexpected keybind document";
        return state;
      }
      for (auto it = value->begin(); it != value->end(); ++it) {
        Binding binding;
        binding.chord = it.key();
        fillFromJson(it.value(), binding);
        bindings.emplace(binding.chord, std::move(binding));
      }
    } catch (const nlohmann::json::exception& error) {
      state.error = std::string("could not parse keybinds: ") + error.what();
      return state;
    }

    std::vector<Binding> effectiveBindings;
    effectiveBindings.reserve(bindings.size());
    for (const auto& [chord, binding] : bindings) {
      (void)chord;
      effectiveBindings.push_back(binding);
    }

    std::unordered_map<std::string, ManagedShadow> savedShadows;
    if (!store.path().empty()) {
      settings::Store saved(store.path());
      if (saved.load()) {
        if (const toml::table* managed = saved.getTable("keybinds"); managed != nullptr) {
          for (const auto& [key, node] : *managed) {
            Binding binding;
            binding.chord = std::string(key.str());
            fillFromToml(node, binding);
            savedShadows.emplace(
                binding.chord,
                classifyManagedAction(effectiveBindings, binding.chord, binding.action, modKey)
            );
          }
        }
      }
    }

    if (const toml::table* managed = store.getTable("keybinds"); managed != nullptr) {
      for (const auto& [key, node] : *managed) {
        Binding binding;
        binding.chord = std::string(key.str());
        fillFromToml(node, binding);
        binding.managed = true;
        if (const auto shadow = savedShadows.find(binding.chord); shadow != savedShadows.end()) {
          binding.actionShadowed = shadow->second.actionShadowed;
          binding.activeAction = shadow->second.activeAction;
        }
        bindings[binding.chord] = std::move(binding);
      }
    }

    for (auto& [chord, binding] : bindings) {
      (void)chord;
      finishBinding(binding, modKey);
      if (binding.action.empty() && !binding.hasRelease()) {
        continue;
      }
      if (binding.managed) {
        ++state.managedCount;
        if (binding.actionShadowed) {
          ++state.inactiveCount;
        }
      }
      state.bindings.push_back(std::move(binding));
    }

    std::ranges::sort(state.bindings, [](const Binding& lhs, const Binding& rhs) {
      const std::string lhsGroup = groupOrderKey(lhs.group);
      const std::string rhsGroup = groupOrderKey(rhs.group);
      if (lhsGroup != rhsGroup) {
        return lhsGroup < rhsGroup;
      }
      if (lhs.description != rhs.description) {
        return lhs.description < rhs.description;
      }
      if (lhs.action != rhs.action) {
        return lhs.action < rhs.action;
      }
      return lhs.chord < rhs.chord;
    });
    return state;
  }

  void writeBinding(settings::Store& store, const Binding& binding) {
    if (binding.chord.empty()) {
      return;
    }
    const std::string path = "keybinds." + binding.chord;
    if (binding.isSimple()) {
      store.setString(path, binding.action);
      return;
    }

    toml::table table;
    if (!binding.action.empty()) {
      table.insert("action", binding.action);
    }
    if (binding.hasRelease()) {
      table.insert("release", *binding.release);
    }
    if (!binding.repeat) {
      table.insert("repeat", false);
    }
    if (binding.allowWhenLocked) {
      table.insert("allow_when_locked", true);
    }
    if (binding.allowWhenInhibited) {
      table.insert("allow_when_inhibited", true);
    }
    if (binding.cooldownMs.has_value()) {
      table.insert("cooldown_ms", *binding.cooldownMs);
    }
    store.setTable(path, std::move(table));
  }

  void removeBinding(settings::Store& store, std::string_view chord) {
    if (!chord.empty()) {
      (void)store.remove("keybinds." + std::string(chord));
    }
  }

  std::string groupOrderKey(std::string_view group) {
    static constexpr std::array<std::string_view, 10> kOrder{
        "Apps",
        "Screencasting",
        "Focus",
        "Move & size",
        "Windows",
        "Scratchpad",
        "Workspaces",
        "Outputs",
        "Overview",
        "System",
    };
    for (std::size_t i = 0; i < kOrder.size(); ++i) {
      if (group == kOrder[i]) {
        return std::string(1, static_cast<char>('A' + i)) + std::string(group);
      }
    }
    return "Z" + std::string(group);
  }

  std::string actionTitle(const Binding& binding) {
    if (binding.action.starts_with("spawn ")) {
      return "Run: " + binding.action.substr(6);
    }
    if (binding.action.starts_with("spawn-floating ")) {
      return "Run floating: " + binding.action.substr(15);
    }
    if (!binding.description.empty()) {
      return binding.description;
    }
    if (!binding.action.empty()) {
      return binding.action;
    }
    if (binding.hasRelease()) {
      return "Release action: " + *binding.release;
    }
    return "Unnamed action";
  }

} // namespace keybinds
