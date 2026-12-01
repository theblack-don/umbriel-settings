#pragma once

#include "core/schema.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace schema_meta {

  struct FieldMeta {
    std::string label;
    std::string unit;
    std::string description;
  };

  struct Section {
    std::string id;
    std::string title;
    std::vector<std::string> paths;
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

} // namespace schema_meta
