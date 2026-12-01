#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <toml++/toml.hpp>

namespace settings {

  // In-memory model of the managed settings file. Edits stay in this object
  // until save() is called; discard() drops them. Unknown keys loaded from disk
  // are preserved.
  class Store {
  public:
    Store() = default;
    explicit Store(std::filesystem::path path);

    void setPath(std::filesystem::path path);
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return m_path; }

    [[nodiscard]] bool load(std::string* error = nullptr);
    [[nodiscard]] bool save(std::string* error = nullptr);
    void discard();
    void markSaved();

    [[nodiscard]] bool dirty() const noexcept { return m_dirty; }
    [[nodiscard]] bool loaded() const noexcept { return m_loaded; }
    [[nodiscard]] const std::string& loadError() const noexcept { return m_loadError; }

    [[nodiscard]] bool contains(std::string_view path) const;
    [[nodiscard]] const toml::node* get(std::string_view path) const;

    void setBool(std::string_view path, bool value);
    void setInt(std::string_view path, int value);
    void setDouble(std::string_view path, double value);
    void setString(std::string_view path, std::string_view value);
    void setStringArray(std::string_view path, const std::vector<std::string>& values);
    void setIntArray(std::string_view path, const std::vector<int>& values);
    void setDoubleArray(std::string_view path, const std::vector<double>& values);
    void setTableArray(std::string_view path, const std::vector<toml::table>& tables);
    void setTable(std::string_view path, toml::table table);
    bool remove(std::string_view path);

    [[nodiscard]] const toml::table* getTable(std::string_view path) const;
    [[nodiscard]] const toml::array* getArray(std::string_view path) const;
    [[nodiscard]] std::vector<std::string> tableKeys(std::string_view path) const;

    [[nodiscard]] std::string serialize() const;

  private:
    static std::vector<std::string> splitPath(std::string_view path);
    [[nodiscard]] toml::table* ensureTable(const std::vector<std::string>& parts, std::string& error);
    static bool removeAt(toml::table& table, const std::vector<std::string>& parts);

    std::filesystem::path m_path;
    toml::table m_table;
    bool m_loaded = false;
    bool m_dirty = false;
    std::string m_loadError;
  };

} // namespace settings
