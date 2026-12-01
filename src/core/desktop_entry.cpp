#include "core/desktop_entry.h"

#include <glib.h>

#include <algorithm>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

  std::string lower(std::string_view text) {
    std::string value(text);
    for (char& c : value) {
      if (c >= 'A' && c <= 'Z') {
        c = static_cast<char>(c + ('a' - 'A'));
      }
    }
    return value;
  }

  std::string getString(GKeyFile* file, std::string_view key) {
    gchar* value = g_key_file_get_string(file, "Desktop Entry", std::string(key).c_str(), nullptr);
    std::string result = value == nullptr ? std::string{} : std::string(value);
    g_free(value);
    return result;
  }

  bool getBoolean(GKeyFile* file, std::string_view key) {
    GError* error = nullptr;
    const gboolean value =
        g_key_file_get_boolean(file, "Desktop Entry", std::string(key).c_str(), &error);
    if (error != nullptr) {
      g_error_free(error);
      return false;
    }
    return value;
  }

  std::vector<std::string> getStringList(GKeyFile* file, std::string_view key) {
    gsize count = 0;
    gchar** values =
        g_key_file_get_string_list(file, "Desktop Entry", std::string(key).c_str(), &count, nullptr);
    std::vector<std::string> result;
    if (values == nullptr) {
      return result;
    }
    for (gsize i = 0; i < count; ++i) {
      if (values[i] != nullptr && values[i][0] != '\0') {
        result.emplace_back(values[i]);
      }
    }
    g_strfreev(values);
    return result;
  }

} // namespace

namespace desktop_entry {

  Catalog discover(const std::vector<std::filesystem::path>& applicationDirs) {
    Catalog catalog;
    std::unordered_set<std::string> seen;

    for (const std::filesystem::path& directory : applicationDirs) {
      std::error_code ec;
      if (!std::filesystem::is_directory(directory, ec) || ec) {
        continue;
      }

      for (std::filesystem::recursive_directory_iterator it(
               directory, std::filesystem::directory_options::skip_permission_denied, ec
           ),
           end;
           !ec && it != end;
           it.increment(ec)) {
        if (!it->is_regular_file(ec) || ec || it->path().extension() != ".desktop") {
          continue;
        }

        const std::filesystem::path relative = std::filesystem::relative(it->path(), directory, ec);
        if (ec || relative.empty()) {
          continue;
        }
        std::string id = relative.generic_string();
        std::ranges::replace(id, '/', '-');
        if (!seen.insert(id).second) {
          continue;
        }

        GKeyFile* file = g_key_file_new();
        GError* error = nullptr;
        if (!g_key_file_load_from_file(file, it->path().c_str(), G_KEY_FILE_NONE, &error)) {
          if (error != nullptr) {
            g_error_free(error);
          }
          g_key_file_free(file);
          continue;
        }

        const std::string type = getString(file, "Type");
        if (type != "Application" || getBoolean(file, "Hidden")) {
          g_key_file_free(file);
          continue;
        }

        App app;
        app.id = id;
        app.name = getString(file, "Name");
        if (app.name.empty()) {
          app.name = app.id;
        }
        app.genericName = getString(file, "GenericName");
        app.icon = getString(file, "Icon");
        app.mimeTypes = getStringList(file, "MimeType");
        app.path = it->path();
        app.noDisplay = getBoolean(file, "NoDisplay");
        g_key_file_free(file);
        catalog.apps.push_back(std::move(app));
      }
    }

    std::ranges::sort(catalog.apps, [](const App& lhs, const App& rhs) {
      if (lhs.noDisplay != rhs.noDisplay) {
        return !lhs.noDisplay;
      }
      const std::string lhsName = lower(lhs.name);
      const std::string rhsName = lower(rhs.name);
      if (lhsName != rhsName) {
        return lhsName < rhsName;
      }
      return lhs.id < rhs.id;
    });
    catalog.byId.reserve(catalog.apps.size());
    for (std::size_t i = 0; i < catalog.apps.size(); ++i) {
      catalog.byId.emplace(catalog.apps[i].id, i);
    }
    return catalog;
  }

  const App* find(const Catalog& catalog, std::string_view id) {
    const auto found = catalog.byId.find(std::string(id));
    return found == catalog.byId.end() ? nullptr : &catalog.apps[found->second];
  }

} // namespace desktop_entry
