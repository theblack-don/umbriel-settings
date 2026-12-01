#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace desktop_entry {

  struct App {
    std::string id;
    std::string name;
    std::string genericName;
    std::string icon;
    std::vector<std::string> mimeTypes;
    std::filesystem::path path;
    bool noDisplay = false;
  };

  struct Catalog {
    std::vector<App> apps;
    std::unordered_map<std::string, std::size_t> byId;
  };

  // applicationDirs should be ordered from highest to lowest precedence.
  [[nodiscard]] Catalog discover(const std::vector<std::filesystem::path>& applicationDirs);
  [[nodiscard]] const App* find(const Catalog& catalog, std::string_view id);

} // namespace desktop_entry
