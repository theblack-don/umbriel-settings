#include "core/apply.h"
#include "core/command.h"
#include "core/file_io.h"
#include "core/include_manager.h"
#include "core/keybinds.h"
#include "core/settings_store.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <toml++/toml.hpp>
#include <unistd.h>

namespace {

  int g_failures = 0;

  void expect(bool condition, std::string_view message) {
    if (!condition) {
      std::cerr << "FAIL: " << message << '\n';
      ++g_failures;
    }
  }

  bool includesFile(std::string_view text, std::string_view fileName) {
    try {
      const toml::table document = toml::parse(text);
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

  void testIncludeEditor() {
    std::string error;
    bool changed = false;

    {
      std::string text = "# user comment\n[include.optional]\nfiles = [\"noctalia.toml\"]\n";
      expect(config_edit::ensureOptionalIncludeText(text, "umbriel-settings.toml", changed, error), "inline include edit");
      expect(changed, "inline include changed");
      expect(text.find("# user comment") != std::string::npos, "inline include preserves comments");
      expect(includesFile(text, "umbriel-settings.toml"), "inline include contains new file");
      expect(includesFile(text, "noctalia.toml"), "inline include keeps old file");
    }

    {
      std::string text =
          "[include.optional]\nfiles = [\n  \"noctalia.toml\"\n]\n";
      expect(
          config_edit::ensureOptionalIncludeText(text, "umbriel-settings.toml", changed, error),
          "multiline include edit"
      );
      expect(includesFile(text, "umbriel-settings.toml"), "multiline include contains new file");
      expect(includesFile(text, "noctalia.toml"), "multiline include keeps old file");
    }

    {
      std::string text = "[include.optional]\nfiles = []\n";
      expect(config_edit::ensureOptionalIncludeText(text, "umbriel-settings.toml", changed, error), "empty include edit");
      expect(changed, "empty include changed");
      expect(includesFile(text, "umbriel-settings.toml"), "empty include contains new file");
    }

    {
      std::string text = "[include.optional]\nfiles = [\"umbriel-settings.toml\"]\n";
      expect(
          config_edit::ensureOptionalIncludeText(text, "umbriel-settings.toml", changed, error),
          "already-present include edit"
      );
      expect(!changed, "already-present include is unchanged");
    }

    {
      std::string text = "[general]\nshow_cheatsheet = true\n";
      expect(config_edit::ensureOptionalIncludeText(text, "umbriel-settings.toml", changed, error), "append include table");
      expect(changed, "append include changed");
      expect(includesFile(text, "umbriel-settings.toml"), "appended include contains new file");
    }
  }

  void testStore(const std::filesystem::path& directory) {
    const std::filesystem::path path = directory / "store.toml";
    {
      std::ofstream out(path);
      out << "[appearance]\ncorner_radius = 12\n";
    }

    settings::Store store(path);
    std::string error;
    expect(store.load(&error), "store loads");
    expect(store.get("appearance.corner_radius") != nullptr, "store reads existing key");
    store.setBool("general.xwayland", false);
    store.setString("general.mod_key", "Super");
    store.setStringArray("general.autostart", {"noctalia", "kitty"});
    store.setDouble("output.eDP-1.scale", 1.25);
    store.setIntArray("output.eDP-1.position", {100, -20});
    expect(store.dirty(), "store marks edits dirty");
    expect(store.save(&error), "store saves");

    settings::Store reloaded(path);
    expect(reloaded.load(&error), "reloaded store loads");
    const toml::node* xwayland = reloaded.get("general.xwayland");
    expect(xwayland != nullptr && xwayland->value<bool>().value_or(true) == false, "store round-trips booleans");
    const toml::node* modKey = reloaded.get("general.mod_key");
    expect(modKey != nullptr && modKey->value<std::string>().value_or("") == "Super", "store round-trips strings");
    const toml::node* autostart = reloaded.get("general.autostart");
    expect(autostart != nullptr && autostart->is_array() && autostart->as_array()->size() == 2, "store round-trips arrays");
    const toml::node* scale = reloaded.get("output.eDP-1.scale");
    expect(
        scale != nullptr && scale->value<double>().value_or(0.0) == 1.25,
        "store round-trips floating-point values"
    );
    const toml::node* position = reloaded.get("output.eDP-1.position");
    expect(
        position != nullptr && position->is_array() && position->as_array()->size() == 2,
        "store round-trips integer arrays"
    );

    expect(reloaded.remove("appearance.corner_radius"), "store removes a key");
    expect(reloaded.save(&error), "store saves after removal");
    expect(!reloaded.contains("appearance.corner_radius"), "store removal persists");
  }

  void testKeybindSyntax() {
    const auto superQ = keybinds::parseChord("Super+Q", "Super");
    expect(superQ.has_value(), "parses Super+Q");
    if (superQ.has_value()) {
      expect(keybinds::formatChord(*superQ, "Super") == "Super+Q", "formats Super+Q");
    }

    const auto modReturn = keybinds::parseChord("Mod+Return", "Super");
    expect(modReturn.has_value(), "parses Mod+Return");
    if (modReturn.has_value()) {
      expect(keybinds::formatChord(*modReturn, "Super") == "Super+Return", "Mod follows Super config");
    }

    const auto modReturnAlt = keybinds::parseChord("Mod+Return", "Alt");
    expect(
        modReturnAlt.has_value() && keybinds::formatChord(*modReturnAlt, "Alt") == "Alt+Return",
        "Mod follows Alt config"
    );

    const auto media = keybinds::parseChord("XF86AudioMute", "Super");
    expect(media.has_value() && keybinds::formatChord(*media, "Super") == "XF86AudioMute", "bare media key");
    expect(!keybinds::parseChord("Super+WheelUp", "Super").has_value(), "wheel binds are read-only");
    expect(!keybinds::parseChord("submap[resize],Super+H", "Super").has_value(), "submap binds are read-only");
    expect(
        keybinds::canonicalChord("Mod+Q", "Super") == keybinds::canonicalChord("Super+Q", "Super"),
        "canonical chord keeps Mod and Super equivalent"
    );
  }

  void testKeybindStore(const std::filesystem::path& directory) {
    const std::filesystem::path path = directory / "keybinds-store.toml";
    settings::Store store(path);
    std::string error;
    expect(store.load(&error), "keybind store loads");

    keybinds::Binding simple{
        .chord = "Super+Q",
        .action = "window-close",
        .managed = true,
    };
    keybinds::writeBinding(store, simple);
    const toml::node* simpleNode = store.get("keybinds.Super+Q");
    expect(
        simpleNode != nullptr && simpleNode->is_string()
            && simpleNode->value<std::string>().value_or("") == "window-close",
        "simple keybind writes a string"
    );

    keybinds::Binding table{
        .chord = "Super+Shift+Escape",
        .action = "shortcuts-inhibit-toggle",
        .repeat = false,
        .allowWhenInhibited = true,
        .managed = true,
    };
    keybinds::writeBinding(store, table);
    const toml::node* tableNode = store.get("keybinds.Super+Shift+Escape");
    expect(
        tableNode != nullptr && tableNode->is_table() && tableNode->as_table()->get("repeat") != nullptr,
        "table keybind preserves table fields"
    );
    keybinds::removeBinding(store, "Super+Q");
    expect(!store.contains("keybinds.Super+Q"), "managed keybind can be removed");
  }

  void testApply(const std::filesystem::path& directory) {
    if (!command::exists("umbriel")) {
      std::cerr << "SKIP: apply test (umbriel is not on PATH)\n";
      return;
    }

    const std::filesystem::path config = directory / "config.toml";
    const std::filesystem::path managed = directory / "umbriel-settings.toml";
    std::ofstream out(config);
    out << "[general]\nxwayland = true\n\n[include.optional]\nfiles = [\"noctalia.toml\"]\n";
    out.close();

    const std::string content = "# candidate\n[general]\nxwayland = false\n";
    const settings::ApplyResult result = settings::applyManagedSettings(config, managed, content, false);
    expect(result.ok, "apply validates and saves: " + result.error);
    expect(result.includeChanged, "apply reports the include change");

    std::string text;
    expect(files::readText(config, text), "apply leaves a readable config");
    expect(includesFile(text, "umbriel-settings.toml"), "apply adds the managed include");
    expect(std::filesystem::is_regular_file(managed), "apply writes the managed file");

    std::string settingsText;
    expect(files::readText(managed, settingsText), "apply output is readable");
    expect(settingsText.find("xwayland = false") != std::string::npos, "apply writes the candidate content");
  }

} // namespace

int main() {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() / ("umbriel-settings-test-" + std::to_string(::getpid()));
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root);
  const std::string state = (root / "state").string();
  (void)::setenv("XDG_STATE_HOME", state.c_str(), 1);

  testIncludeEditor();
  testStore(root);
  testKeybindSyntax();
  testKeybindStore(root);
  testApply(root);

  std::filesystem::remove_all(root);
  if (g_failures != 0) {
    std::cerr << g_failures << " test(s) failed\n";
    return 1;
  }
  std::cout << "all core tests passed\n";
  return 0;
}
