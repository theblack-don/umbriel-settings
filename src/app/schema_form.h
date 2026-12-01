#pragma once

#include "core/schema.h"

#include <nlohmann/json.hpp>

#include <functional>
#include <memory>
#include <string>

class Node;

namespace schema_form {

  struct Context {
    const schema::Option& option;
    const nlohmann::json* value = nullptr;
    bool hasValue = false;
    bool managed = false;
    bool enabled = true;
    float scale = 1.0F;
    std::string unit;
    std::string defaultLabel = "Device default";
    std::string placeholder;
    std::function<void(const nlohmann::json&)> stage;
    std::function<void()> clear;
  };

  [[nodiscard]] std::unique_ptr<Node> buildControl(const Context& context);

} // namespace schema_form
