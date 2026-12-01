#include "core/gsettings.h"

#include <gio/gio.h>
#define G_SETTINGS_ENABLE_BACKEND
#include <gio/gsettingsbackend.h>

#include <string>
#include <string_view>

namespace {

  struct Handle {
    GSettingsSchema* schema = nullptr;
    GSettings* settings = nullptr;

    ~Handle() {
      if (settings != nullptr) {
        g_object_unref(settings);
      }
      if (schema != nullptr) {
        g_settings_schema_unref(schema);
      }
    }
  };

  bool open(std::string_view schemaName, std::string_view key, Handle& handle, std::string& error) {
    GSettingsSchemaSource* source = g_settings_schema_source_get_default();
    if (source == nullptr) {
      error = "GSettings schema source is unavailable";
      return false;
    }

    const std::string schema(schemaName);
    handle.schema = g_settings_schema_source_lookup(source, schema.c_str(), TRUE);
    if (handle.schema == nullptr) {
      error = "GSettings schema " + schema + " is not installed";
      return false;
    }

    const std::string keyName(key);
    if (!g_settings_schema_has_key(handle.schema, keyName.c_str())) {
      error = "GSettings key " + keyName + " is missing from schema " + schema;
      return false;
    }

    if (g_settings_backend_get_default() == nullptr) {
      error = "GSettings backend is unavailable";
      return false;
    }

    handle.settings = g_settings_new_full(handle.schema, nullptr, nullptr);
    if (handle.settings == nullptr) {
      error = "could not open GSettings schema " + schema;
      return false;
    }
    return true;
  }

  bool expectType(Handle& handle, std::string_view key, const GVariantType* expected, std::string& error) {
    const std::string keyName(key);
    GSettingsSchemaKey* schemaKey = g_settings_schema_get_key(handle.schema, keyName.c_str());
    if (schemaKey == nullptr) {
      error = "GSettings key " + keyName + " is unavailable";
      return false;
    }
    const bool matches = g_variant_type_equal(g_settings_schema_key_get_value_type(schemaKey), expected);
    g_settings_schema_key_unref(schemaKey);
    if (!matches) {
      error = "GSettings key " + keyName + " has an unexpected type";
      return false;
    }
    return true;
  }

} // namespace

namespace gsettings {

  bool available(std::string_view schema, std::string_view key) {
    Handle handle;
    std::string error;
    return open(schema, key, handle, error);
  }

  StringResult readString(std::string_view schema, std::string_view key) {
    StringResult result;
    Handle handle;
    if (!open(schema, key, handle, result.error)) {
      return result;
    }
    if (!expectType(handle, key, G_VARIANT_TYPE_STRING, result.error)) {
      return result;
    }
    gchar* value = g_settings_get_string(handle.settings, std::string(key).c_str());
    result.value = value == nullptr ? std::string{} : std::string(value);
    g_free(value);
    result.ok = true;
    return result;
  }

  IntResult readInt(std::string_view schema, std::string_view key) {
    IntResult result;
    Handle handle;
    if (!open(schema, key, handle, result.error)) {
      return result;
    }
    if (!expectType(handle, key, G_VARIANT_TYPE_INT32, result.error)) {
      return result;
    }
    result.value = g_settings_get_int(handle.settings, std::string(key).c_str());
    result.ok = true;
    return result;
  }

  Result applyString(
      std::string_view schema, std::string_view key, const std::optional<std::string>& value
  ) {
    Result result;
    Handle handle;
    if (!open(schema, key, handle, result.error)) {
      return result;
    }
    if (!expectType(handle, key, G_VARIANT_TYPE_STRING, result.error)) {
      return result;
    }
    const std::string keyName(key);
    if (value.has_value()) {
      if (!g_settings_set_string(handle.settings, keyName.c_str(), value->c_str())) {
        result.error = "could not set GSettings key " + keyName;
        return result;
      }
    } else {
      g_settings_reset(handle.settings, keyName.c_str());
    }
    g_settings_sync();
    result.ok = true;
    return result;
  }

  Result applyInt(std::string_view schema, std::string_view key, const std::optional<int>& value) {
    Result result;
    Handle handle;
    if (!open(schema, key, handle, result.error)) {
      return result;
    }
    if (!expectType(handle, key, G_VARIANT_TYPE_INT32, result.error)) {
      return result;
    }
    const std::string keyName(key);
    if (value.has_value()) {
      if (!g_settings_set_int(handle.settings, keyName.c_str(), *value)) {
        result.error = "could not set GSettings key " + keyName;
        return result;
      }
    } else {
      g_settings_reset(handle.settings, keyName.c_str());
    }
    g_settings_sync();
    result.ok = true;
    return result;
  }

} // namespace gsettings
