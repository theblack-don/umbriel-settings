#pragma once

#include "core/settings_store.h"

#include "core/input/key_chord.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <toml++/toml.hpp>

namespace keybinds {

  struct Binding {
    std::string chord;
    std::string action;
    std::optional<std::string> release;
    bool repeat = true;
    bool allowWhenLocked = false;
    bool allowWhenInhibited = false;
    std::optional<int> cooldownMs;

    bool managed = false;
    bool keyboardEditable = false;
    std::string group;
    std::string description;

    bool actionShadowed = false;
    std::string activeAction;

    [[nodiscard]] bool hasRelease() const noexcept { return release.has_value() && !release->empty(); }
    [[nodiscard]] bool isSimple() const noexcept {
      return !action.empty() && !hasRelease() && repeat && !allowWhenLocked && !allowWhenInhibited
          && !cooldownMs.has_value();
    }
  };

  struct State {
    std::vector<Binding> bindings;
    std::string error;
    std::size_t managedCount = 0;
    std::size_t inactiveCount = 0;
  };

  struct ManagedShadow {
    bool actionShadowed = false;
    std::string activeAction;
  };

  [[nodiscard]] ManagedShadow classifyManagedAction(
      const std::vector<Binding>& effective,
      std::string_view managedChord,
      std::string_view managedAction,
      std::string_view modKey
  );

  // Reads the merged effective [keybinds] table through
  // `umbriel config get keybinds --json`, overlays staged edits from `store`,
  // and adds managed bindings that are not in the effective config yet.
  [[nodiscard]] State load(const settings::Store& store, std::string_view modKey);

  [[nodiscard]] std::optional<KeyChord> parseChord(std::string_view spec, std::string_view modKey);
  [[nodiscard]] std::string formatChord(const KeyChord& chord, std::string_view modKey);
  [[nodiscard]] std::string canonicalChord(std::string_view spec, std::string_view modKey);

  // Writes the binding to the managed store. Simple bindings are stored as
  // strings; table-form fields are preserved when needed.
  void writeBinding(settings::Store& store, const Binding& binding);
  void removeBinding(settings::Store& store, std::string_view chord);

  [[nodiscard]] std::string groupOrderKey(std::string_view group);
  [[nodiscard]] std::string actionTitle(const Binding& binding);

} // namespace keybinds
