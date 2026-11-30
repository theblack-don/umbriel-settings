#pragma once

#include <filesystem>

namespace app {

  struct AssetPaths {
    std::filesystem::path appRoot;
    std::filesystem::path libraryRoot;
    std::filesystem::path icon;
  };

  // Resolves the asset directories before paths::setAssetRoots() is called.
  // Precedence: explicit environment override, installed datadir, source tree.
  [[nodiscard]] AssetPaths locateAssets();

} // namespace app
