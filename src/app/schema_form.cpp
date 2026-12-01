#include "app/schema_form.h"

#include "ui/builders.h"
#include "ui/controls/label.h"
#include "ui/controls/list_drag.h"
#include "ui/controls/list_editor.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <format>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace {

  std::string formatNumber(double value) {
    std::string text = std::format("{:.3F}", value);
    while (!text.empty() && text.back() == '0') {
      text.pop_back();
    }
    if (!text.empty() && text.back() == '.') {
      text.pop_back();
    }
    return text;
  }

  std::string formatValue(double value, std::string_view unit) {
    std::string text = formatNumber(value);
    if (!unit.empty()) {
      text += " ";
      text += unit;
    }
    return text;
  }

  std::string enumLabel(std::string_view value) {
    std::string text(value);
    bool capitalize = true;
    for (char& c : text) {
      if (c == '_' || c == '-') {
        c = ' ';
        capitalize = true;
        continue;
      }
      if (capitalize && c >= 'a' && c <= 'z') {
        c = static_cast<char>(c - ('a' - 'A'));
      }
      capitalize = c == ' ';
    }
    return text;
  }

  bool boolValue(const schema_form::Context& context) {
    if (context.value != nullptr && context.value->is_boolean()) {
      return context.value->get<bool>();
    }
    return context.option.hasDefault && context.option.defaultValue.is_boolean()
        && context.option.defaultValue.get<bool>();
  }

  int intValue(const schema_form::Context& context) {
    if (context.value != nullptr && context.value->is_number_integer()) {
      return context.value->get<int>();
    }
    if (context.option.hasDefault && context.option.defaultValue.is_number_integer()) {
      return context.option.defaultValue.get<int>();
    }
    return context.option.min.has_value() ? static_cast<int>(std::floor(*context.option.min)) : 0;
  }

  double floatValue(const schema_form::Context& context) {
    if (context.value != nullptr && context.value->is_number()) {
      return context.value->get<double>();
    }
    if (context.option.hasDefault && context.option.defaultValue.is_number()) {
      return context.option.defaultValue.get<double>();
    }
    return context.option.min.value_or(0.0);
  }

  std::string stringValue(const schema_form::Context& context) {
    if (context.value != nullptr && context.value->is_string()) {
      return context.value->get<std::string>();
    }
    if (context.option.hasDefault && context.option.defaultValue.is_string()) {
      return context.option.defaultValue.get<std::string>();
    }
    return {};
  }

  std::vector<std::string> stringArrayValue(const schema_form::Context& context) {
    const nlohmann::json* value = context.value;
    if ((value == nullptr || !value->is_array()) && context.option.hasDefault
        && context.option.defaultValue.is_array()) {
      value = &context.option.defaultValue;
    }
    std::vector<std::string> items;
    if (value != nullptr && value->is_array()) {
      for (const nlohmann::json& item : *value) {
        if (item.is_string()) {
          items.push_back(item.get<std::string>());
        }
      }
    }
    return items;
  }

  std::string readOnlyText(const schema_form::Context& context) {
    if (context.value == nullptr) {
      return "Unset";
    }
    if (context.value->is_string()) {
      return context.value->get<std::string>();
    }
    if (context.value->is_array()) {
      std::string text;
      for (const nlohmann::json& item : *context.value) {
        if (!text.empty()) {
          text += ", ";
        }
        text += item.is_string() ? item.get<std::string>() : item.dump();
      }
      return text;
    }
    if (context.value->is_number() && !context.unit.empty()) {
      return context.value->dump() + " " + context.unit;
    }
    return context.value->dump();
  }

  std::unique_ptr<Node> readOnly(const schema_form::Context& context) {
    return ui::label({
        .text = readOnlyText(context),
        .fontSize = Style::fontSizeCaption * context.scale,
        .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
    });
  }

  std::unique_ptr<Node> buildEnum(const schema_form::Context& context) {
    if (context.option.values.empty()) {
      return readOnly(context);
    }
    const bool includeDefault =
        !context.option.hasDefault && (context.managed || !context.hasValue);

    std::vector<std::optional<std::string>> choices;
    if (includeDefault) {
      choices.emplace_back(std::nullopt);
    }
    for (const std::string& value : context.option.values) {
      choices.emplace_back(value);
    }

    const std::string current = stringValue(context);
    std::size_t selected = 0;
    if (!(includeDefault && !context.hasValue)) {
      for (std::size_t i = 0; i < choices.size(); ++i) {
        if (choices[i].has_value() && *choices[i] == current) {
          selected = i;
          break;
        }
      }
      if (includeDefault && selected == 0) {
        selected = 1;
      }
    }

    const auto choiceLabel = [defaultLabel = context.defaultLabel](
                                 const std::optional<std::string>& value
                             ) {
      return value.has_value() ? enumLabel(*value) : defaultLabel;
    };
    const auto publish =
        [choices, stage = context.stage, clear = context.clear](std::size_t index) {
          if (index >= choices.size()) {
            return;
          }
          if (!choices[index].has_value()) {
            if (clear != nullptr) {
              clear();
            }
            return;
          }
          if (stage != nullptr) {
            stage(nlohmann::json(*choices[index]));
          }
        };

    if (choices.size() <= 4) {
      std::vector<ui::SegmentedOption> options;
      options.reserve(choices.size());
      for (const std::optional<std::string>& choice : choices) {
        options.push_back({.label = choiceLabel(choice)});
      }
      return ui::segmented({
          .options = std::move(options),
          .selectedIndex = selected,
          .fontSize = Style::fontSizeCaption * context.scale,
          .scale = context.scale,
          .compact = true,
          .width = std::max(220.0F, 82.0F * static_cast<float>(choices.size())) * context.scale,
          .onChange = publish,
      });
    }

    auto row = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * context.scale,
        .fillWidth = true,
    });
    for (std::size_t i = 0; i < choices.size(); ++i) {
      const bool isSelected = i == selected;
      row->addChild(ui::button({
          .text = choiceLabel(choices[i]),
          .fontSize = Style::fontSizeCaption * context.scale,
          .selected = isSelected,
          .variant = isSelected ? ButtonVariant::Primary : ButtonVariant::Default,
          .minHeight = Style::controlHeightSm * context.scale,
          .paddingV = Style::spaceXs * context.scale,
          .paddingH = Style::spaceSm * context.scale,
          .radius = Style::scaledRadiusMd(context.scale),
          .onClick = [publish, i]() { publish(i); },
      }));
    }
    return row;
  }

  double fallbackNumber(const schema::Option& option) {
    const double minimum = option.min.value_or(0.0);
    const double maximum = option.max.value_or(minimum);
    return minimum <= 0.0 && 0.0 <= maximum ? 0.0 : minimum;
  }

  std::unique_ptr<Node> buildBool(const schema_form::Context& context) {
    if (context.option.hasDefault) {
      return ui::toggle({
          .checked = boolValue(context),
          .enabled = true,
          .scale = context.scale,
          .onChange =
              [stage = context.stage](bool value) {
                if (stage != nullptr) {
                  stage(nlohmann::json(value));
                }
              },
      });
    }

    const bool includeDefault = context.managed || !context.hasValue;
    std::size_t selected = 0;
    if (context.hasValue) {
      selected = (includeDefault ? 1 : 0) + (boolValue(context) ? 1 : 0);
    }
    std::vector<ui::SegmentedOption> options;
    if (includeDefault) {
      options.push_back({.label = context.defaultLabel});
    }
    options.push_back({.label = "Off"});
    options.push_back({.label = "On"});
    return ui::segmented({
        .options = std::move(options),
        .selectedIndex = selected,
        .fontSize = Style::fontSizeCaption * context.scale,
        .scale = context.scale,
        .compact = true,
        .width = 260.0F * context.scale,
        .onChange =
            [includeDefault, stage = context.stage, clear = context.clear](std::size_t index) {
              if (includeDefault && index == 0) {
                if (clear != nullptr) {
                  clear();
                }
                return;
              }
              if (stage != nullptr) {
                stage(nlohmann::json(index == (includeDefault ? 2U : 1U)));
              }
            },
    });
  }

  std::unique_ptr<Node> buildIntScalar(const schema_form::Context& context) {
    int minimum = context.option.min.has_value() ? static_cast<int>(std::floor(*context.option.min)) : 0;
    int maximum = context.option.max.has_value() ? static_cast<int>(std::ceil(*context.option.max)) : 1000;
    if (maximum < minimum) {
      maximum = minimum;
    }
    const std::optional<std::string> suffix =
        context.unit.empty() ? std::nullopt : std::optional<std::string>(" " + context.unit);
    return ui::stepper({
        .minValue = minimum,
        .maxValue = maximum,
        .step = 1,
        .value = intValue(context),
        .scale = context.scale,
        .valueSuffix = suffix,
        .width = 170.0F * context.scale,
        .onValueCommitted =
            [stage = context.stage](int value) {
              if (stage != nullptr) {
                stage(nlohmann::json(value));
              }
            },
    });
  }

  std::unique_ptr<Node> buildFloatScalar(const schema_form::Context& context) {
    const double minimum = context.option.min.value_or(0.0);
    const double maximum = context.option.max.value_or(1.0);
    const double range = std::max(0.0, maximum - minimum);
    const double step = range <= 2.0 ? 0.01 : range <= 20.0 ? 0.1 : 1.0;
    const double current = floatValue(context);

    auto valueLabel = ui::label({
        .text = formatValue(current, context.unit),
        .fontSize = Style::fontSizeMini * context.scale,
        .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
    });
    Label* valueLabelPtr = valueLabel.get();

    auto slider = ui::slider({
        .minValue = minimum,
        .maxValue = maximum,
        .step = step,
        .value = current,
        .enabled = true,
        .flexGrow = 1.0F,
        .onValueChanged =
            [valueLabelPtr, unit = context.unit](double value) {
              valueLabelPtr->setText(formatValue(value, unit));
            },
    });
    Slider* sliderPtr = slider.get();
    sliderPtr->setOnDragEnd([sliderPtr, current, stage = context.stage]() {
      if (stage != nullptr && std::abs(sliderPtr->value() - current) > 1e-9) {
        stage(nlohmann::json(sliderPtr->value()));
      }
    });

    auto column = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * context.scale,
        .fillWidth = true,
    });
    column->addChild(std::move(slider));
    column->addChild(std::move(valueLabel));
    return column;
  }

  std::unique_ptr<Node> buildNullableScalar(const schema_form::Context& context, bool floating) {
    const bool includeDefault = context.managed || !context.hasValue;
    if (!includeDefault) {
      return floating ? buildFloatScalar(context) : buildIntScalar(context);
    }

    const double fallback = fallbackNumber(context.option);
    auto column = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * context.scale,
        .fillWidth = true,
    });
    std::vector<ui::SegmentedOption> modes;
    modes.push_back({.label = context.defaultLabel});
    modes.push_back({.label = "Custom"});
    column->addChild(ui::segmented({
        .options = std::move(modes),
        .selectedIndex = context.hasValue ? 1U : 0U,
        .fontSize = Style::fontSizeCaption * context.scale,
        .scale = context.scale,
        .compact = true,
        .width = 220.0F * context.scale,
        .onChange =
            [stage = context.stage, clear = context.clear, hasValue = context.hasValue, fallback,
             floating](std::size_t index) {
              if (index == 0) {
                if (clear != nullptr) {
                  clear();
                }
                return;
              }
              if (hasValue || stage == nullptr) {
                return;
              }
              if (floating) {
                stage(nlohmann::json(fallback));
              } else {
                stage(nlohmann::json(static_cast<int>(std::floor(fallback))));
              }
            },
    }));
    if (context.hasValue) {
      column->addChild(floating ? buildFloatScalar(context) : buildIntScalar(context));
    }
    return column;
  }

  std::unique_ptr<Node> buildString(const schema_form::Context& context) {
    const std::string current = stringValue(context);
    const auto submit =
        [stage = context.stage, clear = context.clear, hasDefault = context.option.hasDefault](
            const std::string& value
        ) {
          if (value.empty() && !hasDefault) {
            if (clear != nullptr) {
              clear();
            }
            return;
          }
          if (stage != nullptr) {
            stage(nlohmann::json(value));
          }
        };
    const bool accelProfile =
        !context.option.values.empty() && context.option.format == "accel_profile";
    std::string placeholder = context.placeholder;
    if (placeholder.empty()) {
      placeholder = context.option.hasDefault ? std::string{}
          : accelProfile                     ? std::string("flat, adaptive, or custom curve")
                                             : context.defaultLabel;
    }
    return ui::input({
        .value = current,
        .placeholder = placeholder,
        .fontSize = Style::fontSizeBody * context.scale,
        .controlHeight = Style::controlHeight * context.scale,
        .horizontalPadding = Style::spaceSm * context.scale,
        .clearButtonEnabled = true,
        .invalid = false,
        .height = Style::controlHeight * context.scale,
        .flexGrow = 1.0F,
        .onSubmit = submit,
        .submitOnFocusLoss = true,
    });
  }

  bool parseNumberList(std::string_view text, std::vector<double>& values) {
    values.clear();
    std::size_t index = 0;
    while (index < text.size()) {
      while (index < text.size()
             && (text[index] == ',' || std::isspace(static_cast<unsigned char>(text[index])))) {
        ++index;
      }
      if (index >= text.size()) {
        break;
      }
      const std::size_t start = index;
      while (index < text.size() && text[index] != ','
             && !std::isspace(static_cast<unsigned char>(text[index]))) {
        ++index;
      }
      const std::string_view token = text.substr(start, index - start);
      double value = 0.0;
      const auto [end, error] =
          std::from_chars(token.data(), token.data() + token.size(), value);
      if (error != std::errc{} || end != token.data() + token.size() || !std::isfinite(value)) {
        values.clear();
        return false;
      }
      values.push_back(value);
    }
    return true;
  }

  std::unique_ptr<Node> buildFloatArray(const schema_form::Context& context) {
    const nlohmann::json* value = context.value;
    if ((value == nullptr || !value->is_array()) && context.option.hasDefault
        && context.option.defaultValue.is_array()) {
      value = &context.option.defaultValue;
    }
    std::string initial;
    if (value != nullptr && value->is_array()) {
      for (const nlohmann::json& item : *value) {
        if (item.is_number()) {
          if (!initial.empty()) {
            initial += ' ';
          }
          initial += std::format("{}", item.get<double>());
        }
      }
    }

    auto errorLabel = ui::label({
        .text = "",
        .fontSize = Style::fontSizeMini * context.scale,
        .color = colorSpecFromRole(ColorRole::Error),
    });
    Label* errorLabelPtr = errorLabel.get();

    const auto submit =
        [errorLabelPtr, initial, stage = context.stage, clear = context.clear](const std::string& text) {
          if (text == initial) {
            errorLabelPtr->setText("");
            return;
          }
          std::vector<double> numbers;
          if (!parseNumberList(text, numbers)) {
            errorLabelPtr->setText("Use comma or space separated numbers.");
            return;
          }
          errorLabelPtr->setText("");
          if (numbers.empty()) {
            if (clear != nullptr) {
              clear();
            } else if (stage != nullptr) {
              stage(nlohmann::json::array());
            }
            return;
          }
          if (stage != nullptr) {
            nlohmann::json array = nlohmann::json::array();
            for (const double number : numbers) {
              array.push_back(number);
            }
            stage(array);
          }
        };

    auto column = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * context.scale,
        .fillWidth = true,
    });
    column->addChild(ui::input({
        .value = initial,
        .placeholder = std::string("Comma or space separated numbers"),
        .fontSize = Style::fontSizeBody * context.scale,
        .controlHeight = Style::controlHeight * context.scale,
        .horizontalPadding = Style::spaceSm * context.scale,
        .clearButtonEnabled = true,
        .invalid = false,
        .height = Style::controlHeight * context.scale,
        .flexGrow = 1.0F,
        .onSubmit = submit,
        .submitOnFocusLoss = true,
    }));
    column->addChild(std::move(errorLabel));
    return column;
  }

  std::unique_ptr<Node> buildEnumOrArray(const schema_form::Context& context) {
    if (context.option.values.empty()) {
      return readOnly(context);
    }

    std::set<std::string> selected;
    if (context.value != nullptr) {
      if (context.value->is_string()) {
        selected.insert(context.value->get<std::string>());
      } else if (context.value->is_array()) {
        for (const nlohmann::json& item : *context.value) {
          if (item.is_string()) {
            selected.insert(item.get<std::string>());
          }
        }
      }
    }
    if (selected.contains("all")) {
      selected.clear();
      selected.insert("all");
    }

    const auto publish =
        [values = context.option.values, selected, stage = context.stage](const std::string& value) {
          if (stage == nullptr) {
            return;
          }
          if (value == "all") {
            stage(selected.contains("all") ? nlohmann::json::array() : nlohmann::json("all"));
            return;
          }
          std::set<std::string> next = selected;
          next.erase("all");
          if (next.contains(value)) {
            next.erase(value);
          } else {
            next.insert(value);
          }
          nlohmann::json array = nlohmann::json::array();
          for (const std::string& option : values) {
            if (next.contains(option)) {
              array.push_back(option);
            }
          }
          stage(array);
        };

    auto row = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * context.scale,
        .fillWidth = true,
    });
    for (const std::string& value : context.option.values) {
      const bool isSelected = selected.contains(value);
      row->addChild(ui::button({
          .text = enumLabel(value),
          .fontSize = Style::fontSizeCaption * context.scale,
          .selected = isSelected,
          .variant = isSelected ? ButtonVariant::Primary : ButtonVariant::Default,
          .minHeight = Style::controlHeightSm * context.scale,
          .paddingV = Style::spaceXs * context.scale,
          .paddingH = Style::spaceSm * context.scale,
          .radius = Style::scaledRadiusMd(context.scale),
          .onClick = [publish, value]() { publish(value); },
      }));
    }
    return row;
  }

  std::unique_ptr<Node> buildStringArray(const schema_form::Context& context) {
    auto items = std::make_shared<std::vector<std::string>>(stringArrayValue(context));
    auto editor = std::make_unique<ListEditor>();
    editor->setScale(context.scale);
    editor->setMaxItems(3);
    editor->setAddLabel("Add");
    editor->setDragTooltip("Reorder");
    editor->setSuggestedOptions({
        {.value = "minimize", .label = "Minimize", .icon = ""},
        {.value = "maximize", .label = "Maximize", .icon = ""},
        {.value = "close", .label = "Close", .icon = ""},
    });
    editor->setItems(*items);

    const auto publish = [items, stage = context.stage]() {
      if (stage == nullptr) {
        return;
      }
      nlohmann::json array = nlohmann::json::array();
      for (const std::string& item : *items) {
        array.push_back(item);
      }
      stage(array);
    };
    editor->setOnAddRequested([items, publish](std::string value) {
      if (value.empty() || std::ranges::find(*items, value) != items->end()) {
        return;
      }
      items->push_back(std::move(value));
      publish();
    });
    editor->setOnAddPickerRequested([items, publish]() {
      for (const std::string_view suggestion : {"minimize", "maximize", "close"}) {
        if (std::ranges::find(*items, suggestion) == items->end()) {
          items->emplace_back(suggestion);
          publish();
          return;
        }
      }
    });
    editor->setOnRemoveRequested([items, publish](std::size_t index) {
      if (index >= items->size()) {
        return;
      }
      items->erase(items->begin() + static_cast<std::ptrdiff_t>(index));
      publish();
    });
    editor->setOnMoveRequested([items, publish](std::size_t from, std::size_t to) {
      if (moveListItem(*items, from, to)) {
        publish();
      }
    });
    return editor;
  }

} // namespace

namespace schema_form {

  std::unique_ptr<Node> buildControl(const Context& context) {
    if (!context.enabled) {
      return readOnly(context);
    }

    switch (context.option.kind) {
    case schema::Kind::Bool:
      return buildBool(context);

    case schema::Kind::Int:
      return context.option.hasDefault ? buildIntScalar(context)
                                       : buildNullableScalar(context, false);

    case schema::Kind::Float:
      return context.option.hasDefault ? buildFloatScalar(context)
                                       : buildNullableScalar(context, true);

    case schema::Kind::Enum:
      return buildEnum(context);

    case schema::Kind::String:
      return buildString(context);

    case schema::Kind::FloatArray:
      return buildFloatArray(context);

    case schema::Kind::EnumOrArray:
      return buildEnumOrArray(context);

    case schema::Kind::StringArray:
      return buildStringArray(context);

    default:
      break;
    }
    return readOnly(context);
  }

} // namespace schema_form
