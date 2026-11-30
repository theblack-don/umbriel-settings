#include "app/application.h"
#include "app/assets.h"
#include "app/palette.h"
#include "core/application_identity.h"
#include "core/files/resource_paths.h"
#include "core/input/key_modifiers.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "core/ui_strings.h"
#include "core/umbriel.h"
#include "render/codecs/codecs.h"
#include "ui/controls/input.h"

#include <xkbcommon/xkbcommon-keysyms.h>

#include <charconv>
#include <clocale>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {

  constexpr Logger kLog("main");

  struct Options {
    bool help = false;
    bool version = false;
    float scale = 1.0F;
    std::filesystem::path configPath = umbriel::defaultConfigPath();
    std::string page = "overview";
  };

  std::string keyNameLabel(std::string_view name) {
    if (name == "Return") {
      return "Enter";
    }
    if (name == "KP_Enter") {
      return "Numpad Enter";
    }
    if (name == "space") {
      return "Space";
    }
    if (name == "Prior") {
      return "Page Up";
    }
    if (name == "Next") {
      return "Page Down";
    }
    if (name == "Escape") {
      return "Escape";
    }
    if (name == "Tab" || name == "ISO_Left_Tab") {
      return "Tab";
    }
    if (name == "BackSpace") {
      return "Backspace";
    }
    if (name == "Delete") {
      return "Delete";
    }
    if (name == "Insert") {
      return "Insert";
    }
    if (name == "Home") {
      return "Home";
    }
    if (name == "End") {
      return "End";
    }
    if (name == "Left") {
      return "Left";
    }
    if (name == "Right") {
      return "Right";
    }
    if (name == "Up") {
      return "Up";
    }
    if (name == "Down") {
      return "Down";
    }
    return {};
  }

  void installInputMatchers() {
    KeybindMatcher::setMatcher(KeybindAction::Cancel, [](std::uint32_t sym, std::uint32_t) {
      return sym == XKB_KEY_Escape;
    });
    KeybindMatcher::setMatcher(KeybindAction::Validate, [](std::uint32_t sym, std::uint32_t modifiers) {
      return sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter
          || (sym == XKB_KEY_space && (modifiers & (KeyMod::Ctrl | KeyMod::Alt | KeyMod::Super)) == 0);
    });
    KeybindMatcher::setMatcher(KeybindAction::Left, [](std::uint32_t sym, std::uint32_t) {
      return sym == XKB_KEY_Left;
    });
    KeybindMatcher::setMatcher(KeybindAction::Right, [](std::uint32_t sym, std::uint32_t) {
      return sym == XKB_KEY_Right;
    });
    KeybindMatcher::setMatcher(KeybindAction::Up, [](std::uint32_t sym, std::uint32_t) {
      return sym == XKB_KEY_Up;
    });
    KeybindMatcher::setMatcher(KeybindAction::Down, [](std::uint32_t sym, std::uint32_t) {
      return sym == XKB_KEY_Down;
    });
    KeybindMatcher::setMatcher(KeybindAction::TabNext, [](std::uint32_t sym, std::uint32_t modifiers) {
      return sym == XKB_KEY_Tab && (modifiers & KeyMod::Shift) == 0;
    });
    KeybindMatcher::setMatcher(KeybindAction::TabPrevious, [](std::uint32_t sym, std::uint32_t modifiers) {
      return (sym == XKB_KEY_Tab && (modifiers & KeyMod::Shift) != 0)
          || sym == XKB_KEY_ISO_Left_Tab;
    });
    KeybindMatcher::setMatcher(KeybindAction::SelectAll, [](std::uint32_t sym, std::uint32_t modifiers) {
      return sym == XKB_KEY_a && (modifiers & KeyMod::Ctrl) != 0;
    });
    KeybindMatcher::setMatcher(KeybindAction::Copy, [](std::uint32_t sym, std::uint32_t modifiers) {
      return sym == XKB_KEY_c && (modifiers & KeyMod::Ctrl) != 0;
    });
    KeybindMatcher::setMatcher(KeybindAction::Delete, [](std::uint32_t sym, std::uint32_t) {
      return sym == XKB_KEY_Delete;
    });
    Input::setValidateKeyMatcher([](std::uint32_t sym, std::uint32_t modifiers) {
      return sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter
          || (sym == XKB_KEY_space && (modifiers & (KeyMod::Ctrl | KeyMod::Alt | KeyMod::Super)) == 0);
    });
  }

  std::optional<float> parseScale(std::string_view text) {
    float value = 0.0F;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || value < 0.5F || value > 4.0F) {
      return std::nullopt;
    }
    return value;
  }

  std::optional<Options> parseOptions(int argc, char** argv, std::string& error) {
    Options options;

    if (const char* envScale = std::getenv("UMBRIEL_SETTINGS_SCALE"); envScale != nullptr && envScale[0] != '\0') {
      if (const auto scale = parseScale(envScale); scale.has_value()) {
        options.scale = *scale;
      }
    }

    for (int i = 1; i < argc; ++i) {
      const std::string_view arg(argv[i]);
      if (arg == "--help" || arg == "-h") {
        options.help = true;
        continue;
      }
      if (arg == "--version" || arg == "-v" || arg == "-V") {
        options.version = true;
        continue;
      }
      if (arg == "--scale") {
        if (i + 1 >= argc) {
          error = "--scale requires a value";
          return std::nullopt;
        }
        const auto scale = parseScale(argv[++i]);
        if (!scale.has_value()) {
          error = "invalid --scale value (expected 0.5 through 4.0)";
          return std::nullopt;
        }
        options.scale = *scale;
        continue;
      }
      if (arg == "--config" || arg == "-c") {
        if (i + 1 >= argc) {
          error = std::string(arg) + " requires a path";
          return std::nullopt;
        }
        options.configPath = argv[++i];
        continue;
      }
      if (arg == "--page") {
        if (i + 1 >= argc) {
          error = "--page requires a page id";
          return std::nullopt;
        }
        options.page = argv[++i];
        continue;
      }
      error = std::format("unknown option: {}", arg);
      return std::nullopt;
    }
    return options;
  }

  void printHelp() {
    std::cout << "Usage: umbriel-settings [options]\n\n"
                 "Options:\n"
                 "  -h, --help            Show this help\n"
                 "  -v, --version         Print the version\n"
                 "      --scale <n>       UI scale, 0.5 through 4.0 (default 1.0)\n"
                 "  -c, --config <path>   Umbriel config.toml (default ~/.config/umbriel/config.toml)\n"
                 "      --page <id>       Open Overview, General, Displays, and so on\n\n"
                 "Environment:\n"
                 "  UMBRIEL_SETTINGS_SCALE          Default UI scale\n"
                 "  UMBRIEL_SETTINGS_ASSETS_DIR     Override the application asset root\n"
                 "  UMBRIEL_SETTINGS_LIBRARY_ASSETS_DIR\n"
                 "                                   Override the noctalia-ui asset root\n";
  }

} // namespace

int main(int argc, char** argv) {
  std::setlocale(LC_ALL, "");

  std::string optionError;
  const std::optional<Options> options = parseOptions(argc, argv, optionError);
  if (!options.has_value()) {
    std::cerr << "umbriel-settings: " << optionError << '\n';
    return 2;
  }
  if (options->help) {
    printHelp();
    return 0;
  }
  if (options->version) {
    std::cout << "umbriel-settings " << UMBRIEL_SETTINGS_VERSION << '\n';
    return 0;
  }

  setApplicationIdentity({.name = "umbriel-settings", .envPrefix = "UMBRIEL_SETTINGS"});
  setUiStrings({
      .keyName = keyNameLabel,
      .selectPlaceholder = [] { return std::string("Select an option"); },
  });

  try {
    const app::AssetPaths assets = app::locateAssets();
    paths::setAssetRoots({.application = assets.appRoot, .library = assets.libraryRoot});
  } catch (const std::exception& error) {
    std::cerr << "umbriel-settings: asset setup failed: " << error.what() << '\n';
    return 1;
  }

  initLogFile();
  initLogLevelFromEnvironment();
  codecs::installImageDecoder();
  installInputMatchers();

  kLog.info("umbriel-settings {} starting", UMBRIEL_SETTINGS_VERSION);

  Application application;
  if (!application.initialize(options->scale, options->configPath, options->page)) {
    return 1;
  }
  return application.run();
}
