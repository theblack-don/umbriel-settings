#include "app/assets.h"

#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>

namespace {

  bool isDirectory(const std::filesystem::path& path) {
    std::error_code ec;
    return !path.empty() && std::filesystem::is_directory(path, ec) && !ec;
  }

  bool hasLibraryAssets(const std::filesystem::path& path) {
    std::error_code ec;
    return isDirectory(path) && std::filesystem::is_regular_file(path / "fonts" / "noctalia-tabler.ttf", ec) && !ec
        && std::filesystem::is_regular_file(path / "fonts" / "tabler.json", ec) && !ec;
  }

  std::filesystem::path envPath(const char* name) {
    const char* value = std::getenv(name);
    if (value == nullptr || value[0] == '\0') {
      return {};
    }
    return std::filesystem::path(value);
  }

  std::filesystem::path installedAssetsRoot() {
    std::filesystem::path prefix(UMBRIEL_SETTINGS_INSTALL_PREFIX);
    std::filesystem::path datadir(UMBRIEL_SETTINGS_INSTALL_DATADIR);
    if (datadir.is_absolute()) {
      return datadir / "umbriel-settings" / "assets";
    }
    return prefix / datadir / "umbriel-settings" / "assets";
  }

} // namespace

namespace app {

  AssetPaths locateAssets() {
    AssetPaths paths;

    const std::filesystem::path installed = installedAssetsRoot();
    const std::filesystem::path sourceApp = UMBRIEL_SETTINGS_SOURCE_ASSETS;
    const std::filesystem::path sourceLibrary = UMBRIEL_SETTINGS_SOURCE_LIBRARY_ASSETS;

    if (const auto override = envPath("UMBRIEL_SETTINGS_ASSETS_DIR"); isDirectory(override)) {
      paths.appRoot = override;
    } else if (isDirectory(installed)) {
      paths.appRoot = installed;
    } else {
      paths.appRoot = sourceApp;
    }

    if (const auto override = envPath("UMBRIEL_SETTINGS_LIBRARY_ASSETS_DIR"); hasLibraryAssets(override)) {
      paths.libraryRoot = override;
    } else if (hasLibraryAssets(paths.appRoot)) {
      paths.libraryRoot = paths.appRoot;
    } else if (hasLibraryAssets(installed)) {
      paths.libraryRoot = installed;
    } else {
      paths.libraryRoot = sourceLibrary;
    }

    if (!isDirectory(paths.appRoot)) {
      paths.appRoot = paths.libraryRoot;
    }

    paths.icon = paths.appRoot / "umbriel-settings.png";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(paths.icon, ec) || ec) {
      paths.icon = sourceApp / "umbriel-settings.png";
    }
    return paths;
  }

} // namespace app
