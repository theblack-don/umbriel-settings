#pragma once

#include "core/schema.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace schema_meta {

  struct SchemaCounts {
    std::size_t totalOptions = 0;
    std::size_t containers = 0;
    std::size_t editableLeaves = 0;
    std::size_t readOnlyLeaves = 0;
    std::size_t fileManagedPaths = 0;
    std::size_t sections = 0;
  };

  struct FieldMeta {
    std::string label;
    std::string unit;
    std::string description;
  };

  struct Section {
    std::string id;
    std::string title;
    std::vector<std::string> paths;
    std::string tabId;
    std::string tabTitle;
  };

  [[nodiscard]] const std::vector<Section>& appearanceSections();
  [[nodiscard]] const std::vector<Section>& inputSections();
  [[nodiscard]] const std::vector<Section>& layoutSections();
  [[nodiscard]] FieldMeta fieldMeta(std::string_view path);
  [[nodiscard]] FieldMeta autoMeta(std::string_view path);
  [[nodiscard]] std::string_view ownerPage(std::string_view path);
  [[nodiscard]] std::optional<std::string> readOnlyReason(std::string_view path, schema::Kind kind);
  [[nodiscard]] bool isEditableKind(schema::Kind kind);
  [[nodiscard]] std::string_view sectionTitle(std::string_view section);
  [[nodiscard]] std::string_view advancedTabId(std::string_view section);
  [[nodiscard]] SchemaCounts schemaCounts(const schema::Catalog& catalog);
  [[nodiscard]] bool matchesAdvancedQuery(
      std::string_view query, std::string_view section, const schema::Option& option
  );

} // namespace schema_meta
