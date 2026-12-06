#include "app/window.h"

#include "app/palette.h"
#include "app/schema_form.h"
#include "app/shortcuts_inhibit.h"
#include "core/apply.h"
#include "core/external_edits.h"
#include "core/gsettings.h"
#include "core/log.h"
#include "core/mime_apps.h"
#include "core/schema_meta.h"
#include "core/xdg.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/render_context.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/checkbox.h"
#include "ui/controls/collapsible.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/list_editor.h"
#include "ui/controls/segmented.h"
#include "ui/controls/separator.h"
#include "ui/controls/toggle.h"
#include "ui/palette.h"
#include "ui/scroll_into_view.h"
#include "ui/style.h"
#include "core/input/key_modifiers.h"
#include "util/string_utils.h"
#include "wayland/toplevel_surface.h"
#include "wayland/wayland_connection.h"
#include "wayland/wayland_seat.h"

#include <xkbcommon/xkbcommon-keysyms.h>
#include <linux/input-event-codes.h>
#include <unistd.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

  constexpr Logger kLog("window");

  constexpr float kWindowWidth = 1100.0F;
  constexpr float kWindowHeight = 700.0F;
  constexpr float kWindowMinWidth = 860.0F;
  constexpr float kWindowMinHeight = 520.0F;
  constexpr float kSidebarWidth = 218.0F;
  constexpr float kContentMaxWidth = 1120.0F;
  constexpr float kCanvasWidth = 600.0F;
  constexpr float kCanvasHeight = 250.0F;
  constexpr float kCanvasPadding = 24.0F;
  constexpr float kSnapDistance = 16.0F;
  constexpr std::string_view kInputScrollFactor = "input.touchpad.scroll_factor";
  constexpr std::string_view kInputScrollHorizontal = "input.touchpad.scroll_factor.horizontal";
  constexpr std::string_view kInputScrollVertical = "input.touchpad.scroll_factor.vertical";

  [[nodiscard]] std::pair<int, int> modeDimensions(std::string_view mode) {
    const std::size_t xPos = mode.find('x');
    if (xPos == std::string_view::npos) {
      return {0, 0};
    }
    int width = 0;
    int height = 0;
    const auto [widthEnd, widthError] =
        std::from_chars(mode.data(), mode.data() + xPos, width);
    const std::size_t heightStart = xPos + 1;
    const std::size_t heightEnd = mode.find('@', heightStart);
    const auto [heightEndPtr, heightError] = std::from_chars(
        mode.data() + heightStart,
        mode.data() + (heightEnd == std::string_view::npos ? mode.size() : heightEnd),
        height
    );
    (void)heightEndPtr;
    if (widthError != std::errc{} || heightError != std::errc{} || widthEnd != mode.data() + xPos || width <= 0
        || height <= 0) {
      return {0, 0};
    }
    return {width, height};
  }

  [[nodiscard]] bool rotatedTransform(std::string_view transform) {
    return transform == "90" || transform == "270" || transform == "flipped-90" || transform == "flipped-270";
  }

  std::vector<std::filesystem::path> applicationDirs() {
    std::vector<std::filesystem::path> directories;
    directories.push_back(xdg::dataHome() / "applications");
    for (const std::filesystem::path& directory : xdg::dataDirs()) {
      directories.push_back(directory / "applications");
    }
    return directories;
  }

  std::string normalizedPageId(std::string_view id) {
    std::string normalized;
    for (const char c : id) {
      if (c == ' ' || c == '-' || c == '_') {
        continue;
      }
      normalized.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c);
    }
    return normalized;
  }

  [[nodiscard]] bool isInlineBoolOption(const schema::Option& option) {
    return option.kind == schema::Kind::Bool && option.hasDefault;
  }

  std::string schemaSectionName(std::string_view path) {
    const std::size_t dot = path.find('.');
    std::string section(path.substr(0, dot));
    if (section.ends_with("[]")) {
      section.resize(section.size() - 2);
    }
    return section;
  }

  std::vector<std::string> splitDottedPath(std::string_view path) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= path.size()) {
      const std::size_t dot = path.find('.', start);
      const std::size_t end = dot == std::string_view::npos ? path.size() : dot;
      if (end > start) {
        parts.emplace_back(path.substr(start, end - start));
      }
      if (dot == std::string_view::npos) {
        break;
      }
      start = dot + 1;
    }
    return parts;
  }

  const nlohmann::json* jsonField(const nlohmann::json& root, std::string_view path) {
    const nlohmann::json* current = &root;
    for (const std::string& part : splitDottedPath(path)) {
      if (!current->is_object()) {
        return nullptr;
      }
      const auto found = current->find(part);
      if (found == current->end()) {
        return nullptr;
      }
      current = &*found;
    }
    return current;
  }

  void jsonSetField(nlohmann::json& root, std::string_view path, const nlohmann::json& value) {
    const std::vector<std::string> parts = splitDottedPath(path);
    if (parts.empty()) {
      return;
    }
    nlohmann::json* current = &root;
    for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
      if (!current->is_object()) {
        *current = nlohmann::json::object();
      }
      nlohmann::json& child = (*current)[parts[i]];
      if (!child.is_object()) {
        child = nlohmann::json::object();
      }
      current = &child;
    }
    (*current)[parts.back()] = value;
  }

  void jsonEraseField(nlohmann::json& root, std::string_view path) {
    const std::vector<std::string> parts = splitDottedPath(path);
    if (parts.empty()) {
      return;
    }
    const auto erase = [&](auto&& self, nlohmann::json& node, std::size_t index) -> bool {
      if (!node.is_object()) {
        return false;
      }
      const auto found = node.find(parts[index]);
      if (found == node.end()) {
        return false;
      }
      if (index + 1 == parts.size()) {
        node.erase(found);
      } else {
        if (!found->is_object()) {
          return false;
        }
        self(self, *found, index + 1);
        if (found->is_object() && found->empty()) {
          node.erase(found);
        }
      }
      return node.empty();
    };
    (void)erase(erase, root, 0);
  }

  [[nodiscard]] std::unique_ptr<Label>
  makeLabel(std::string_view text, float size, const ColorSpec& color, FontWeight weight = FontWeight::Normal) {
    return ui::label({
        .text = std::string(text),
        .fontSize = size,
        .fontWeight = weight,
        .color = color,
    });
  }

  [[nodiscard]] std::unique_ptr<Flex>
  makeBadge(std::string_view text, const ColorSpec& fill, const ColorSpec& color, float scale) {
    return ui::row(
        {
            .align = FlexAlign::Center,
            .justify = FlexJustify::Center,
            .gap = 0.0F,
            .paddingV = 2.0F * scale,
            .paddingH = 7.0F * scale,
            .fill = fill,
            .radius = Style::scaledRadiusSm(scale),
        },
        makeLabel(text, Style::fontSizeMini * scale, color, FontWeight::Bold)
    );
  }

  std::unique_ptr<Flex> buildPageHero(
      std::string_view glyph, std::string_view title, std::string_view description, float scale
  ) {
    auto hero = ui::column({
        .align = FlexAlign::Start,
        .gap = Style::spaceXs * scale,
        .fillWidth = true,
        .configure =
            [scale](Flex& flex) {
              flex.setCardStyle(scale, 0.46F);
              flex.setPadding(Style::spaceLg * scale);
            },
    });

    auto row = ui::row({
        .align = FlexAlign::Center,
        .gap = Style::spaceMd * scale,
        .fillWidth = true,
    });
    row->addChild(ui::row(
        {
            .align = FlexAlign::Center,
            .justify = FlexJustify::Center,
            .fill = colorSpecFromRole(ColorRole::Primary, 0.14F),
            .radius = Style::scaledRadiusMd(scale),
            .width = 48.0F * scale,
            .height = 48.0F * scale,
        },
        ui::glyph({
            .glyph = std::string(glyph),
            .glyphSize = 26.0F * scale,
            .color = colorSpecFromRole(ColorRole::Primary),
        })
    ));

    auto text = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * scale,
        .flexGrow = 1.0F,
    });
    auto titleRow = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * scale,
        .fillWidth = true,
    });
    titleRow->addChild(makeLabel(
        title, Style::fontSizeHeader * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
    ));
    titleRow->addChild(makeBadge(
        "Live", colorSpecFromRole(ColorRole::Primary, 0.16F), colorSpecFromRole(ColorRole::Primary), scale
    ));
    text->addChild(std::move(titleRow));
    text->addChild(makeLabel(
        description, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    row->addChild(std::move(text));
    hero->addChild(std::move(row));
    return hero;
  }

  struct TabDefinition {
    std::string id;
    std::string label;
  };

  std::unique_ptr<Flex> buildPillRow(
      const std::vector<TabDefinition>& tabs, std::string_view selectedId, float scale,
      std::function<void(std::string)> onSelect
  ) {
    auto row = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * scale,
        .fillWidth = true,
    });
    for (const TabDefinition& tab : tabs) {
      const bool active = tab.id == selectedId;
      row->addChild(ui::button({
          .text = tab.label,
          .fontSize = Style::fontSizeCaption * scale,
          .variant = active ? ButtonVariant::Primary : ButtonVariant::Default,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick =
              [id = tab.id, onSelect]() {
                if (onSelect != nullptr) {
                  onSelect(id);
                }
              },
      }));
    }
    return row;
  }

  void addOriginBadges(Flex& titleRow, const schema_values::Resolution& resolution, float scale) {
    switch (resolution.origin) {
    case schema_values::Origin::Managed:
      titleRow.addChild(makeBadge(
          "Managed", colorSpecFromRole(ColorRole::Primary, 0.16F), colorSpecFromRole(ColorRole::Primary), scale
      ));
      break;
    case schema_values::Origin::PendingReset:
      titleRow.addChild(makeBadge(
          "Pending reset", colorSpecFromRole(ColorRole::Secondary, 0.16F),
          colorSpecFromRole(ColorRole::Secondary), scale
      ));
      break;
    case schema_values::Origin::NotActive:
      titleRow.addChild(makeBadge(
          "Not active", colorSpecFromRole(ColorRole::ErrorContainer, 0.3F),
          colorSpecFromRole(ColorRole::Error), scale
      ));
      break;
    case schema_values::Origin::Inherited:
      titleRow.addChild(makeBadge(
          "Inherited", colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.65F),
          colorSpecFromRole(ColorRole::OnSurfaceVariant), scale
      ));
      break;
    case schema_values::Origin::Default:
      titleRow.addChild(makeBadge(
          "Default", colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.45F),
          colorSpecFromRole(ColorRole::OnSurfaceVariant), scale
      ));
      break;
    case schema_values::Origin::Unset:
      titleRow.addChild(makeBadge(
          "Unset", colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.45F),
          colorSpecFromRole(ColorRole::OnSurfaceVariant), scale
      ));
      break;
    }
    if (resolution.staged) {
      titleRow.addChild(makeBadge(
          "Staged", colorSpecFromRole(ColorRole::Secondary, 0.16F),
          colorSpecFromRole(ColorRole::Secondary), scale
      ));
    }
  }

  void addStatusRow(
      Flex& parent, std::string_view key, std::string_view value, float scale, bool ellipsize = false
  ) {
    auto row = ui::row({
        .align = FlexAlign::Center,
        .justify = FlexJustify::Start,
        .gap = Style::spaceMd * scale,
        .fillWidth = true,
    });

    auto keyLabel = makeLabel(key, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant));
    keyLabel->setMinWidth(132.0F * scale);
    row->addChild(std::move(keyLabel));

    auto valueLabel = makeLabel(value, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurface));
    valueLabel->setMaxLines(1);
    if (ellipsize) {
      valueLabel->setEllipsize(TextEllipsize::Middle);
    }
    valueLabel->setFlexGrow(1.0F);
    row->addChild(std::move(valueLabel));
    parent.addChild(std::move(row));
  }

  Flex* addSection(Flex& parent, std::string_view title, float scale) {
    auto card = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceSm * scale,
        .configure =
            [scale](Flex& flex) {
              flex.setCardStyle(scale, 0.42F);
              flex.setPadding(Style::cardPadding * scale);
            },
    });
    card->addChild(makeLabel(title, Style::fontSizeTitle * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold));
    Flex* body = card.get();
    parent.addChild(std::move(card));
    return body;
  }

  Flex* addPillRow(Flex& parent, float scale) {
    auto row = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * scale,
        .fillWidth = true,
    });
    Flex* raw = row.get();
    parent.addChild(std::move(row));
    return raw;
  }

  void hideEmptyPillRow(Flex* row) {
    if (row == nullptr || !row->children().empty()) {
      return;
    }
    row->setVisible(false);
    row->setParticipatesInLayout(false);
  }

  Flex* addCollapsibleSection(
      Flex& parent, Flex* pillRow, std::string_view title, std::string_view key,
      std::unordered_set<std::string>& expandedSet, float scale
  ) {
    const std::string sectionKey(key);
    auto* expandedSetPtr = &expandedSet;

    auto card = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceSm * scale,
        .configure =
            [scale](Flex& flex) {
              flex.setCardStyle(scale, 0.42F);
              flex.setPadding(Style::cardPadding * scale);
            },
    });

    auto body = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceSm * scale,
        .configure =
            [scale](Flex& flex) { flex.setPadding(Style::spaceSm * scale, 0.0F, 0.0F, 0.0F); },
    });
    Flex* bodyRaw = body.get();

    auto collapsible = std::make_unique<Collapsible>();
    collapsible->setScale(scale);
    collapsible->setHeaderPadding(Style::spaceXs, 0.0F);
    collapsible->setHeader(makeLabel(
        title, Style::fontSizeTitle * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
    ));
    collapsible->setBody(std::move(body));
    collapsible->setExpandedImmediate(expandedSetPtr->contains(sectionKey));

    Button* pill = nullptr;
    if (pillRow != nullptr) {
      pillRow->addChild(ui::button({
          .out = &pill,
          .text = std::string(title),
          .fontSize = Style::fontSizeCaption * scale,
          .variant = expandedSetPtr->contains(sectionKey) ? ButtonVariant::Primary
                                                         : ButtonVariant::Default,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
      }));
    }

    Collapsible* collapsibleRaw = collapsible.get();
    if (pill != nullptr) {
      pill->setOnClick(
          [expandedSetPtr, sectionKey, pill, collapsibleRaw, scale]() {
            if (expandedSetPtr->contains(sectionKey)) {
              expandedSetPtr->erase(sectionKey);
              pill->setVariant(ButtonVariant::Default);
              collapsibleRaw->setExpanded(false);
              return;
            }
            expandedSetPtr->insert(sectionKey);
            pill->setVariant(ButtonVariant::Primary);
            collapsibleRaw->setExpandedImmediate(true);
            if (ScrollView* scrollView = findEnclosingScrollView(collapsibleRaw)) {
              scrollNodeToScrollViewTop(*scrollView, *collapsibleRaw, Style::spaceMd * scale);
            }
          }
      );
    }
    collapsible->setOnToggle([expandedSetPtr, sectionKey, pill](bool expanded) {
      if (expanded) {
        expandedSetPtr->insert(sectionKey);
      } else {
        expandedSetPtr->erase(sectionKey);
      }
      if (pill != nullptr) {
        pill->setVariant(expanded ? ButtonVariant::Primary : ButtonVariant::Default);
      }
    });

    card->addChild(std::move(collapsible));
    parent.addChild(std::move(card));
    return bodyRaw;
  }

  Flex* addPageSection(
      Flex& parent, Flex* pillRow, std::string_view title, std::string_view key,
      std::unordered_set<std::string>& expandedSet, float scale, bool collapsible
  ) {
    if (!collapsible) {
      return addSection(parent, title, scale);
    }
    return addCollapsibleSection(parent, pillRow, title, key, expandedSet, scale);
  }

  void addMilestoneRow(
      Flex& parent, std::string_view milestone, std::string_view title, std::string_view state, float scale
  ) {
    auto row = ui::row({
        .align = FlexAlign::Center,
        .justify = FlexJustify::Start,
        .gap = Style::spaceSm * scale,
        .fillWidth = true,
    });
    auto code = makeLabel(milestone, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Primary), FontWeight::Bold);
    code->setMinWidth(34.0F * scale);
    row->addChild(std::move(code));
    auto titleLabel = makeLabel(title, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurface));
    titleLabel->setFlexGrow(1.0F);
    row->addChild(std::move(titleLabel));

    const bool done = state == "Done";
    const bool next = state == "Next";
    row->addChild(makeBadge(
        state,
        done ? colorSpecFromRole(ColorRole::Primary, 0.18F)
             : next ? colorSpecFromRole(ColorRole::Secondary, 0.18F)
                    : colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.6F),
        done ? colorSpecFromRole(ColorRole::Primary)
             : next ? colorSpecFromRole(ColorRole::Secondary)
                    : colorSpecFromRole(ColorRole::OnSurfaceVariant),
        scale
    ));
    parent.addChild(std::move(row));
  }

} // namespace

SettingsWindow::SettingsWindow() = default;
SettingsWindow::~SettingsWindow() { destroyWindow(); }

const SettingsWindow::PageInfo& SettingsWindow::pageInfo(Page page) {
  static constexpr PageInfo kOverview{
      .title = "Overview",
      .glyph = "settings",
      .description = "Status and project progress",
      .milestone = "M0",
      .keywords = "overview status home start foundation",
  };
  static constexpr PageInfo kGeneral{
      .title = "General",
      .glyph = "adjustments",
      .description = "Modifier key, Xwayland, startup and focus",
      .milestone = "M1",
      .keywords = "general mod key modifier xwayland cheatsheet focus activate dialogs maximize startup",
  };
  static constexpr PageInfo kAppearance{
      .title = "Appearance",
      .glyph = "palette",
      .description = "Borders, blur, shadows, title bars, tabs",
      .milestone = "M4",
      .keywords = "appearance look theme border radius blur shadow title bar tab",
  };
  static constexpr PageInfo kDisplays{
      .title = "Displays",
      .glyph = "device-desktop",
      .description = "Modes, scaling, rotation, arrangement",
      .milestone = "M2",
      .keywords = "display monitor output screen mode scale rotate position",
  };
  static constexpr PageInfo kInput{
      .title = "Input",
      .glyph = "keyboard",
      .description = "Keyboard, mouse, touchpad, cursor",
      .milestone = "M4",
      .keywords = "input keyboard mouse touchpad trackpad cursor pointer",
  };
  static constexpr PageInfo kLayout{
      .title = "Layout & Workspaces",
      .glyph = "layout",
      .description = "Gaps, scrolling, master, tabs, and workspaces",
      .milestone = "M4",
      .keywords = "layout workspace gap strut scrolling dwindle master stacking tabs overview",
      .id = "layout",
  };
  static constexpr PageInfo kWindowRules{
      .title = "Window Rules",
      .glyph = "window",
      .description = "Match windows and override opening and live properties",
      .milestone = "M6a",
      .keywords = "window rule rules app id title floating size position opacity blur border",
      .id = "windowrules",
  };
  static constexpr PageInfo kHotCorners{
      .title = "Hot Corners",
      .glyph = "corner-down-right",
      .description = "Corner actions and activation delays",
      .milestone = "M4",
      .keywords = "hot corners corner action delay overview spawn shortcut",
      .id = "hotcorners",
  };
  static constexpr PageInfo kAutostart{
      .title = "Autostart",
      .glyph = "rocket",
      .description = "Commands launched when Umbriel starts",
      .milestone = "M4",
      .keywords = "autostart startup launch command exec session",
      .id = "autostart",
  };
  static constexpr PageInfo kKeybinds{
      .title = "Keybinds",
      .glyph = "keyboard",
      .description = "Shortcuts, actions, and managed overrides",
      .milestone = "M2",
      .keywords = "keybind shortcut chord keyboard binding action",
  };
  static constexpr PageInfo kIcons{
      .title = "Icons",
      .glyph = "apps",
      .description = "Icon themes for GTK, Qt, and Noctalia",
      .milestone = "M3",
      .keywords = "icons icon theme apps gtk qt desktop",
  };
  static constexpr PageInfo kCursors{
      .title = "Cursors",
      .glyph = "mouse-2",
      .description = "Cursor theme, size, and previews",
      .milestone = "M3",
      .keywords = "cursor pointer mouse theme size xcursor",
  };
  static constexpr PageInfo kDefaultApps{
      .title = "Default Apps",
      .glyph = "world",
      .description = "Browser, mail, media, documents, files",
      .milestone = "M3",
      .keywords = "default apps mime browser mail media documents files xdg",
  };
  static constexpr PageInfo kAdvanced{
      .title = "Advanced",
      .glyph = "sparkles",
      .description = "Complete schema-generated configuration",
      .milestone = "M4",
      .keywords = "advanced all schema expert raw settings",
  };

  switch (page) {
  case Page::Overview:
    return kOverview;
  case Page::General:
    return kGeneral;
  case Page::Appearance:
    return kAppearance;
  case Page::Displays:
    return kDisplays;
  case Page::Input:
    return kInput;
  case Page::Layout:
    return kLayout;
  case Page::WindowRules:
    return kWindowRules;
  case Page::HotCorners:
    return kHotCorners;
  case Page::Autostart:
    return kAutostart;
  case Page::Keybinds:
    return kKeybinds;
  case Page::Icons:
    return kIcons;
  case Page::Cursors:
    return kCursors;
  case Page::DefaultApps:
    return kDefaultApps;
  case Page::Advanced:
    return kAdvanced;
  case Page::Count:
    break;
  }
  return kOverview;
}

const std::array<SettingsWindow::Page, 14>& SettingsWindow::allPages() {
  static constexpr auto kPages = std::to_array<Page>({
      Page::Overview,
      Page::General,
      Page::Appearance,
      Page::Displays,
      Page::Input,
      Page::Layout,
      Page::WindowRules,
      Page::HotCorners,
      Page::Autostart,
      Page::Keybinds,
      Page::Icons,
      Page::Cursors,
      Page::DefaultApps,
      Page::Advanced,
  });
  static_assert(kPages.size() == static_cast<std::size_t>(Page::Count));
  return kPages;
}

SettingsWindow::Page SettingsWindow::pageFromId(std::string_view id) {
  const std::string normalized = normalizedPageId(id);
  for (const Page page : allPages()) {
    const PageInfo& info = pageInfo(page);
    const std::string_view pageId = info.id.empty() ? info.title : info.id;
    if (normalizedPageId(pageId) == normalized || normalizedPageId(info.title) == normalized) {
      return page;
    }
  }
  return Page::Overview;
}

bool SettingsWindow::isContentSearchPage(Page page) {
  switch (page) {
  case Page::Appearance:
  case Page::Input:
  case Page::Layout:
  case Page::WindowRules:
  case Page::HotCorners:
  case Page::Keybinds:
  case Page::Icons:
  case Page::Cursors:
  case Page::DefaultApps:
  case Page::Advanced:
    return true;
  case Page::Overview:
  case Page::General:
  case Page::Displays:
  case Page::Autostart:
  case Page::Count:
    return false;
  }
  return false;
}

bool SettingsWindow::initialize(
    WaylandConnection& wayland, RenderContext& renderContext, float uiScale, umbriel::State state,
    app::AssetPaths assets, ShortcutsInhibit* shortcuts, std::string initialPage
) {
  m_wayland = &wayland;
  m_renderContext = &renderContext;
  m_shortcuts = shortcuts;
  m_uiScale = std::max(0.5F, uiScale);
  m_state = std::move(state);
  m_assets = std::move(assets);
  m_activePage = pageFromId(initialPage);

  m_store.setPath(m_state.managedPath);
  if (!m_store.load(&m_storeError)) {
    m_applyNotice = m_storeError;
    m_applyNoticeError = true;
  }
  m_keybindModKey = effectiveModKey().value_or("Super");
  reloadKeybinds();
  reloadIconThemes();
  reloadCursorThemes();
  reloadAppCatalog();
  loadSchema();
  captureAppearanceBaseline();
  captureInputBaseline();
  captureLayoutBaseline();
  captureOutputLayoutBaseline();
  refreshWorkspaces();
  refreshWorkspaceRules();
  refreshWindowRules();
  captureAdvancedBaseline();
  refreshHotCorners();
  captureHotCornersBaseline();
  refreshAutostart();
  captureAutostartBaseline();

  if (!m_wayland->hasXdgShell()) {
    kLog.error("the compositor does not expose xdg-shell");
    return false;
  }

  wl_output* output = m_wayland->lastPointerOutput();
  if (output == nullptr) {
    const auto& outputs = m_wayland->outputs();
    if (!outputs.empty()) {
      output = outputs.front().output;
    }
  }
  if (output == nullptr) {
    kLog.error("no Wayland output is available");
    return false;
  }

  const float scale = m_uiScale;
  float desiredWidth = kWindowWidth * scale;
  float desiredHeight = kWindowHeight * scale;
  float minWidth = kWindowMinWidth * scale;
  float minHeight = kWindowMinHeight * scale;
  if (const WaylandOutput* info = m_wayland->findOutputByWl(output); info != nullptr && info->hasUsableGeometry()) {
    const float outputWidth = static_cast<float>(info->effectiveLogicalWidth());
    const float outputHeight = static_cast<float>(info->effectiveLogicalHeight());
    desiredWidth = std::min(desiredWidth, outputWidth);
    desiredHeight = std::min(desiredHeight, outputHeight);
    minWidth = std::min(minWidth, outputWidth);
    minHeight = std::min(minHeight, outputHeight);
  }

  m_surface = std::make_unique<ToplevelSurface>(*m_wayland);
  m_surface->setRenderContext(m_renderContext);
  m_surface->setAnimationManager(&m_animations);
  m_surface->setClosedCallback([this]() {
    if (m_onClose) {
      m_onClose();
    }
  });
  m_surface->setConfigureCallback([this](std::uint32_t /*width*/, std::uint32_t /*height*/) {
    if (m_surface != nullptr) {
      m_surface->requestLayout();
    }
  });
  m_surface->setPrepareFrameCallback([this](bool needsUpdate, bool needsLayout) {
    prepareFrame(needsUpdate, needsLayout);
  });
  m_surface->setScaleChangedCallback([this](float /*scale*/) { requestRebuild(); });

  const ToplevelSurfaceConfig config{
      .width = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::round(desiredWidth))),
      .height = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::round(desiredHeight))),
      .minWidth = static_cast<std::uint32_t>(std::round(minWidth)),
      .minHeight = static_cast<std::uint32_t>(std::round(minHeight)),
      .title = "Umbriel Settings",
      .appId = "dev.noctalia.UmbrielSettings",
      .decorated = true,
  };

  if (!m_surface->initialize(output, config)) {
    kLog.error("failed to create the settings toplevel");
    m_surface.reset();
    return false;
  }

  m_inputDispatcher.setCursorShapeCallback([this](std::uint32_t serial, std::uint32_t shape) {
    if (m_wayland != nullptr) {
      m_wayland->setCursorShape(serial, shape);
    }
  });

  m_rebuildRequested = true;
  m_focusSearchOnRebuild = true;
  m_surface->requestLayout();
  m_wayland->activateSurface(m_surface->wlSurface());
  return true;
}

void SettingsWindow::setOnClose(std::function<void()> callback) { m_onClose = std::move(callback); }

void SettingsWindow::close() {
  if (m_onClose) {
    m_onClose();
  }
}

wl_surface* SettingsWindow::wlSurface() const noexcept {
  return m_surface != nullptr ? m_surface->wlSurface() : nullptr;
}

bool SettingsWindow::ownsKeyboardSurface(wl_surface* surface) const noexcept {
  return m_surface != nullptr && surface != nullptr && surface == m_surface->wlSurface();
}

void SettingsWindow::destroyWindow() {
  setKeybindRecording(false);
  if (m_shortcutInhibitor != nullptr && m_shortcuts != nullptr) {
    ShortcutsInhibit::destroy(m_shortcutInhibitor);
    m_shortcutInhibitor = nullptr;
  }
  m_inputDispatcher.setSceneRoot(nullptr);
  if (m_surface != nullptr) {
    m_surface->setSceneRoot(nullptr);
  }
  m_sceneRoot.reset();
  m_surface.reset();
  m_background = nullptr;
  m_mainContainer = nullptr;
  m_searchInput = nullptr;
  m_keybindActionInput = nullptr;
  m_keybindEditInput = nullptr;
  m_pointerInside = false;
  m_rebuildRequested = false;
}

void SettingsWindow::requestRebuild() {
  if (m_surface == nullptr) {
    return;
  }
  m_rebuildRequested = true;
  m_surface->requestLayout();
}

void SettingsWindow::prepareFrame(bool /*needsUpdate*/, bool needsLayout) {
  if (m_renderContext == nullptr || m_surface == nullptr) {
    return;
  }
  const std::uint32_t width = m_surface->width();
  const std::uint32_t height = m_surface->height();
  if (width == 0 || height == 0) {
    return;
  }

  (void)m_renderContext->makeCurrent(m_surface->renderTarget());
  Renderer& renderer = m_surface->renderTarget().renderer();
  const float floatWidth = static_cast<float>(width);
  const float floatHeight = static_cast<float>(height);
  const bool firstBuild = m_sceneRoot == nullptr;
  const bool sizeChanged = !firstBuild && (m_lastWidth != floatWidth || m_lastHeight != floatHeight);

  if (firstBuild || m_rebuildRequested) {
    buildScene(floatWidth, floatHeight);
    m_lastWidth = floatWidth;
    m_lastHeight = floatHeight;
    m_rebuildRequested = false;
  } else if (sizeChanged || needsLayout) {
    m_sceneRoot->setSize(floatWidth, floatHeight);
    resizeSceneChrome(floatWidth, floatHeight);
    m_sceneRoot->layout(renderer);
    m_lastWidth = floatWidth;
    m_lastHeight = floatHeight;
  }
}

void SettingsWindow::resizeSceneChrome(float width, float height) {
  if (m_background != nullptr) {
    m_background->setSize(width, height);
  }
  if (m_mainContainer != nullptr) {
    m_mainContainer->setSize(width, height);
  }
}

void SettingsWindow::buildScene(float width, float height) {
  const float scale = m_uiScale;
  // Recorders are destroyed with the old scene; do not leave an inhibitor or
  // a stale capture count behind when the page is rebuilt mid-recording.
  m_keybindRecordingCount = 0;
  if (m_shortcutInhibitor != nullptr && m_shortcuts != nullptr) {
    ShortcutsInhibit::destroy(m_shortcutInhibitor);
    m_shortcutInhibitor = nullptr;
  }
  m_inputDispatcher.setSceneRoot(nullptr);
  if (m_surface != nullptr) {
    m_surface->setSceneRoot(nullptr);
  }
  m_sceneRoot.reset();
  m_background = nullptr;
  m_mainContainer = nullptr;
  m_searchInput = nullptr;
  m_keybindActionInput = nullptr;
  m_keybindEditInput = nullptr;

  Renderer& renderer = m_surface->renderTarget().renderer();

  m_sceneRoot = ui::node({.width = width, .height = height});
  m_sceneRoot->setAnimationManager(&m_animations);
  m_sceneRoot->setSize(width, height);

  m_sceneRoot->addChild(ui::box({
      .width = width,
      .height = height,
      .configure = [this](Box& box) {
        m_background = &box;
        box.setPanelStyle();
        box.setRadius(0.0F);
        box.setBorder(clearColor(), 0.0F);
        box.setPosition(0.0F, 0.0F);
        box.setFill(colorSpecFromRole(ColorRole::Surface));
      },
  }));

  auto main = ui::column({
      .align = FlexAlign::Stretch,
      .justify = FlexJustify::Start,
      .gap = Style::spaceMd * scale,
      .padding = Style::spaceLg * scale,
      .width = width,
      .height = height,
  });
  main->addChild(buildHeader(renderer, scale));
  main->addChild(buildFilterRow(scale));

  auto body = ui::row({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceMd * scale,
      .flexGrow = 1.0F,
  });
  body->addChild(buildSidebar(scale));
  body->addChild(ui::separator({.orientation = SeparatorOrientation::VerticalRule}));
  body->addChild(buildContent(renderer, scale));
  main->addChild(std::move(body));

  main->layout(renderer);
  m_mainContainer = static_cast<Flex*>(m_sceneRoot->addChild(std::move(main)));

  m_inputDispatcher.setSceneRoot(m_sceneRoot.get());
  m_inputDispatcher.setTextInputContext(m_surface->wlSurface(), m_wayland->textInputService());
  m_surface->setSceneRoot(m_sceneRoot.get());

  if (m_searchInput != nullptr && (m_focusSearchOnRebuild || m_lastWidth == 0.0F)) {
    m_inputDispatcher.setFocus(m_searchInput->inputArea());
    if (m_restoreSearchCaret && m_focusSearchOnRebuild) {
      // IME preedit is not part of surroundingText; restore the caret only.
      const std::size_t caret = std::min(m_searchCaret, m_searchQuery.size());
      m_searchInput->selectRange(caret, caret);
    }
  }
  m_restoreSearchCaret = false;
  m_focusSearchOnRebuild = false;
}

std::unique_ptr<Node> SettingsWindow::buildHeader(Renderer& renderer, float scale) {
  auto header = ui::row({
      .align = FlexAlign::Center,
      .justify = FlexJustify::Start,
      .gap = Style::spaceMd * scale,
      .fillWidth = true,
  });

  auto logo = ui::image({
      .fit = ImageFit::Contain,
      .width = 42.0F * scale,
      .height = 42.0F * scale,
      .configure =
          [this, &renderer, scale](Image& image) {
            image.setStyleRadius(10.0F, scale);
            image.setSourceFile(
                renderer, m_assets.icon.string(),
                {.targetSize = static_cast<int>(84.0F * scale), .mipmap = true}
            );
          },
  });
  header->addChild(std::move(logo));

  auto titles = ui::column({
      .align = FlexAlign::Start,
      .gap = 0.0F,
  });
  titles->addChild(makeLabel("Umbriel Settings", Style::fontSizeHeader * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold));
  titles->addChild(makeLabel(
      "A standalone control center for the Umbriel compositor", Style::fontSizeCaption * scale,
      colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  header->addChild(std::move(titles));
  header->addChild(ui::spacer());
  header->addChild(makeBadge(
      "M6A COMPLETE", colorSpecFromRole(ColorRole::Primary, 0.16F), colorSpecFromRole(ColorRole::Primary), scale
  ));
  header->addChild(ui::button({
      .text = "Reload",
      .glyph = "refresh",
      .fontSize = Style::fontSizeCaption * scale,
      .glyphSize = Style::fontSizeCaption * scale,
      .variant = ButtonVariant::Ghost,
      .tooltip = "Reload config.toml and the managed settings from disk (Ctrl+R)",
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { reloadConfiguration(); },
  }));
  header->addChild(ui::button({
      .glyph = "x",
      .glyphSize = 18.0F * scale,
      .variant = ButtonVariant::Ghost,
      .tooltip = "Close",
      .minWidth = Style::controlHeight * scale,
      .minHeight = Style::controlHeight * scale,
      .padding = Style::spaceXs * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { close(); },
  }));

  return header;
}

std::unique_ptr<Node> SettingsWindow::buildFilterRow(float scale) {
  auto filters = ui::row({
      .align = FlexAlign::Center,
      .justify = FlexJustify::Start,
      .gap = Style::spaceMd * scale,
      .fillWidth = true,
  });

  const std::string placeholder = m_activePage == Page::Appearance ? "Search appearance…"
      : m_activePage == Page::Input                               ? "Search input…"
      : m_activePage == Page::Layout                              ? "Search layout…"
      : m_activePage == Page::WindowRules                         ? "Search window rules…"
      : m_activePage == Page::Keybinds                            ? "Search keybinds…"
      : m_activePage == Page::Icons                               ? "Search icon themes…"
      : m_activePage == Page::Cursors                             ? "Search cursor themes…"
      : m_activePage == Page::HotCorners                          ? "Search hot corners…"
      : m_activePage == Page::DefaultApps                         ? "Search default apps…"
      : m_activePage == Page::Advanced                            ? "Search all settings…"
                                                                  : "Search pages…";
  filters->addChild(ui::input({
      .out = &m_searchInput,
      .value = m_searchQuery,
      .placeholder = placeholder,
      .fontSize = Style::fontSizeBody * scale,
      .controlHeight = Style::controlHeight * scale,
      .horizontalPadding = Style::spaceSm * scale,
      .clearButtonEnabled = true,
      .width = 330.0F * scale,
      .height = Style::controlHeight * scale,
      .onChange =
          [this](const std::string& value) {
            if (m_searchQuery != value) {
              m_contentScrollState.offset = 0.0F;
            }
            m_restoreSearchCaret = m_searchInput != nullptr;
            if (m_searchInput != nullptr) {
              const std::int32_t raw = m_searchInput->textInputState().cursor;
              const std::size_t caret = static_cast<std::size_t>(std::max<std::int32_t>(raw, 0));
              m_searchCaret = std::min({caret, m_searchInput->value().size(), value.size()});
            }
            m_searchQuery = value;
            m_focusSearchOnRebuild = true;
            m_surface->requestLayout();
            requestRebuild();
          },
  }));

  filters->addChild(ui::spacer());

  if (m_activePage != Page::Advanced) {
    filters->addChild(makeLabel(
        "Advanced", Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    filters->addChild(ui::toggle({
        .checked = m_showAdvanced,
        .scale = scale,
        .onChange =
            [this](bool value) {
              m_showAdvanced = value;
              requestRebuild();
            },
    }));
  }

  if (m_activePage == Page::Keybinds) {
    filters->addChild(makeLabel(
        "Managed only", Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    filters->addChild(ui::toggle({
        .checked = m_keybindManagedOnly,
        .scale = scale,
        .onChange =
            [this](bool value) {
              m_keybindManagedOnly = value;
              requestRebuild();
            },
    }));
  }

  filters->addChild(ui::button({
      .text = "Discard",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges(),
      .variant = ButtonVariant::Ghost,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { discardChanges(); },
  }));
  filters->addChild(ui::button({
      .text = "Apply",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges() && m_store.loaded(),
      .variant = ButtonVariant::Primary,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceMd * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { applyChanges(); },
  }));

  return filters;
}

std::unique_ptr<Node> SettingsWindow::buildSidebar(float scale) {
  auto sidebar = ui::scrollView({
      .state = &m_sidebarScrollState,
      .scrollbarVisible = true,
      .viewportPaddingH = 0.0F,
      .viewportPaddingV = 0.0F,
      .fill = colorSpecFromRole(ColorRole::SurfaceContainerLow, 0.32F),
      .radius = Style::scaledRadiusXl(scale),
      .minWidth = kSidebarWidth * scale,
      .fillHeight = true,
      .width = kSidebarWidth * scale,
      .configure = [](ScrollView& view) { view.clearBorder(); },
  });

  auto* nav = sidebar->content();
  nav->setDirection(FlexDirection::Vertical);
  nav->setAlign(FlexAlign::Stretch);
  nav->setGap(2.0F * scale);
  nav->setPadding(6.0F * scale);

  nav->addChild(makeLabel(
      "SETTINGS", Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant), FontWeight::Bold
  ));

  const bool filteringContent = isContentSearchPage(m_activePage) && !m_searchQuery.empty();
  std::size_t visible = 0;
  for (const Page page : allPages()) {
    const PageInfo& info = pageInfo(page);
    if (!filteringContent && !pageMatchesSearch(info)) {
      continue;
    }
    ++visible;
    const bool selected = (m_searchQuery.empty() || filteringContent) && m_activePage == page;
    nav->addChild(ui::button({
        .text = std::string(info.title),
        .glyph = std::string(info.glyph),
        .fontSize = Style::fontSizeCaption * scale,
        .glyphSize = Style::fontSizeBody * scale,
        .contentAlign = ButtonContentAlign::Start,
        .variant = selected ? ButtonVariant::TabActive : ButtonVariant::Tab,
        .minHeight = Style::controlHeightSm * scale,
        .paddingTop = Style::spaceXs * scale,
        .paddingRight = Style::spaceMd * scale,
        .paddingBottom = Style::spaceXs * scale,
        .paddingLeft = Style::spaceSm * scale,
        .gap = Style::spaceSm * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = [this, page]() { selectPage(page, true); },
        .configure = [selected](Button& button) {
          if (selected && button.label() != nullptr) {
            button.label()->setFontWeight(FontWeight::Bold);
          }
          button.setTabStop(false);
        },
    }));
  }

  if (visible == 0) {
    nav->addChild(ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * scale,
        .padding = Style::spaceSm * scale,
    }, makeLabel("No settings match", Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant))));
  }

  nav->addChild(ui::spacer());
  auto footer = ui::column({
      .align = FlexAlign::Start,
      .gap = 2.0F * scale,
      .padding = Style::spaceSm * scale,
  });
  footer->addChild(makeLabel(
      "Managed settings", Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant), FontWeight::Bold
  ));
  footer->addChild(makeLabel(
      hasPendingChanges() ? "Unapplied edits — review and Apply." : "Changes validate before writing.",
      Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  nav->addChild(std::move(footer));

  return sidebar;
}

bool SettingsWindow::pageMatchesSearch(const PageInfo& info) const {
  if (m_searchQuery.empty()) {
    return true;
  }
  return StringUtils::containsInsensitive(info.title, m_searchQuery)
      || StringUtils::containsInsensitive(info.description, m_searchQuery)
      || StringUtils::containsInsensitive(info.keywords, m_searchQuery);
}

std::size_t SettingsWindow::selectedTabIndex(
    Page page, const std::vector<std::string>& ids
) const {
  if (ids.empty()) {
    return 0;
  }
  const auto found = m_pageTabs.find(page);
  if (found == m_pageTabs.end()) {
    return 0;
  }
  const auto selected = std::ranges::find(ids, found->second);
  return selected == ids.end() ? 0 : static_cast<std::size_t>(selected - ids.begin());
}

void SettingsWindow::selectTab(Page page, std::string id) {
  m_pageTabs[page] = std::move(id);
  m_contentScrollState.offset = 0.0F;
  requestRebuild();
}

void SettingsWindow::selectPage(Page page, bool clearSearch) {
  const bool pageChanged = m_activePage != page;
  const bool queryChanged = clearSearch && !m_searchQuery.empty();
  if (pageChanged || queryChanged) {
    m_contentScrollState.offset = 0.0F;
  }
  m_activePage = page;
  m_restoreSearchCaret = false;
  if (clearSearch) {
    m_searchQuery.clear();
  }
  requestRebuild();
}

std::unique_ptr<Node> SettingsWindow::buildContent(Renderer& renderer, float scale) {
  auto scroll = ui::scrollView({
      .state = &m_contentScrollState,
      .scrollbarVisible = true,
      .viewportPaddingH = 2.0F * scale,
      .viewportPaddingV = Style::spaceSm * scale,
      .fillHeight = true,
      .flexGrow = 1.0F,
      .onScrollChanged = [](float /*offset*/) {},
      .configure = [scale](ScrollView& view) {
        view.clearFill();
        view.clearBorder();
        view.setMaxWidth(kContentMaxWidth * scale);
      },
  });

  auto* content = scroll->content();
  content->setDirection(FlexDirection::Vertical);
  content->setAlign(FlexAlign::Stretch);
  content->setGap(Style::spaceMd * scale);

  auto pageColumn = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceMd * scale,
  });
  pageColumn->setMaxWidth(kContentMaxWidth * scale);
  content = static_cast<Flex*>(content->addChild(std::move(pageColumn)));

  if (isContentSearchPage(m_activePage)) {
    // Content-search pages filter their own rows while the search field is active.
    switch (m_activePage) {
    case Page::Appearance:
      content->addChild(buildAppearancePage(renderer, scale));
      break;
    case Page::Input:
      content->addChild(buildInputPage(renderer, scale));
      break;
    case Page::Layout:
      content->addChild(buildLayoutPage(renderer, scale));
      break;
    case Page::WindowRules:
      content->addChild(buildWindowRulesPage(renderer, scale));
      break;
    case Page::HotCorners:
      content->addChild(buildHotCornersPage(renderer, scale));
      break;
    case Page::Keybinds:
      content->addChild(buildKeybindsPage(renderer, scale));
      break;
    case Page::Icons:
      content->addChild(buildIconsPage(renderer, scale));
      break;
    case Page::Cursors:
      content->addChild(buildCursorsPage(renderer, scale));
      break;
    case Page::DefaultApps:
      content->addChild(buildDefaultAppsPage(renderer, scale));
      break;
    case Page::Advanced:
      content->addChild(buildAdvancedPage(renderer, scale));
      break;
    case Page::Overview:
    case Page::General:
    case Page::Displays:
    case Page::Autostart:
    case Page::Count:
      break;
    }
  } else if (!m_searchQuery.empty()) {
    content->addChild(buildSearchResults(scale));
  } else {
    switch (m_activePage) {
    case Page::Overview:
      content->addChild(buildOverview(renderer, scale));
      break;
    case Page::General:
      content->addChild(buildGeneralPage(renderer, scale));
      break;
    case Page::Displays:
      content->addChild(buildDisplaysPage(renderer, scale));
      break;
    case Page::Autostart:
      content->addChild(buildAutostartPage(renderer, scale));
      break;
    case Page::Appearance:
    case Page::Input:
    case Page::Layout:
    case Page::WindowRules:
    case Page::HotCorners:
    case Page::Keybinds:
    case Page::Icons:
    case Page::Cursors:
    case Page::DefaultApps:
    case Page::Advanced:
    case Page::Count:
      break;
    }
  }

  return scroll;
}

std::unique_ptr<Node> SettingsWindow::buildOverview(Renderer& renderer, float scale) {
  auto page = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceMd * scale,
  });

  addGeneralNotice(*page, scale);

  auto hero = ui::row({
      .align = FlexAlign::Center,
      .justify = FlexJustify::Start,
      .gap = Style::spaceLg * scale,
      .configure =
          [scale](Flex& flex) {
            flex.setCardStyle(scale, 0.48F);
            flex.setPadding(Style::spaceLg * scale);
          },
  });

  auto heroImage = ui::image({
      .fit = ImageFit::Contain,
      .width = 104.0F * scale,
      .height = 104.0F * scale,
      .configure =
          [this, &renderer, scale](Image& image) {
            image.setStyleRadius(22.0F, scale);
            image.setSourceFile(
                renderer, m_assets.icon.string(),
                {.targetSize = static_cast<int>(208.0F * scale), .mipmap = true}
            );
          },
  });
  hero->addChild(std::move(heroImage));

  auto heroText = ui::column({
      .align = FlexAlign::Start,
      .gap = Style::spaceXs * scale,
      .flexGrow = 1.0F,
  });
  heroText->addChild(makeLabel(
      "One place for the compositor", Style::fontSizeHeader * scale, colorSpecFromRole(ColorRole::OnSurface),
      FontWeight::Bold
  ));
  heroText->addChild(makeLabel(
      "Umbriel Settings is a standalone control center built on the same C++ UI framework as Noctalia "
      "Settings. It reads Umbriel's live schema, writes only a managed include file, and never edits your "
      "base configuration without asking.",
      Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  heroText->addChild(makeBadge(
      "Managed settings", colorSpecFromRole(ColorRole::Primary, 0.16F), colorSpecFromRole(ColorRole::Primary), scale
  ));
  hero->addChild(std::move(heroText));
  page->addChild(std::move(hero));

  Flex* environment = addSection(*page, "Environment", scale);
  addStatusRow(
      *environment, "Compositor",
      m_state.compositorRunning ? (m_state.version.empty() ? "Umbriel" : m_state.version) : "Not detected",
      scale
  );
  addStatusRow(*environment, "Configuration", m_state.configPath.string(), scale, true);
  addStatusRow(
      *environment, "Managed file",
      m_state.managedExists ? m_state.managedPath.string() : "Not created yet",
      scale, true
  );
  addStatusRow(
      *environment, "Optional include",
      m_state.includePresent ? "Present in config.toml" : "Added on first Apply",
      scale
  );

  std::string outputs;
  for (const umbriel::Output& output : m_state.outputs) {
    if (!outputs.empty()) {
      outputs += "  ·  ";
    }
    outputs += output.name;
    if (!output.mode.empty()) {
      outputs += " (" + output.mode + ")";
    }
  }
  addStatusRow(*environment, "Outputs", outputs.empty() ? "No active outputs" : outputs, scale, true);
  addStatusRow(
      *environment, "Palette",
      m_state.colors.has_value() ? "Following Umbriel's effective [colors]" : "Built-in fallback palette",
      scale
  );

  Flex* milestones = addSection(*page, "Foundation status", scale);
  addMilestoneRow(*milestones, "M0", "Standalone window, renderer, input and assets", "Done", scale);
  addMilestoneRow(*milestones, "M1", "Managed TOML, validation, include manager, General page", "Done", scale);
  addMilestoneRow(*milestones, "M2", "Keybind editor", "Done", scale);
  addMilestoneRow(*milestones, "M2", "Displays", "Done", scale);
  addMilestoneRow(*milestones, "M3a", "Icons", "Done", scale);
  addMilestoneRow(*milestones, "M3b", "Cursors", "Done", scale);
  addMilestoneRow(*milestones, "M3c", "Default Apps", "Done", scale);
  addMilestoneRow(*milestones, "M4a", "Appearance", "Done", scale);
  addMilestoneRow(*milestones, "M4b", "Input", "Done", scale);
  addMilestoneRow(*milestones, "M4c", "Layout & runtime workspaces", "Done", scale);
  addMilestoneRow(*milestones, "M4c", "Workspace rules", "Done", scale);
  addMilestoneRow(*milestones, "M4d", "Advanced schema browser", "Done", scale);
  addMilestoneRow(*milestones, "M4e", "Hot Corners & Autostart", "Done", scale);
  addMilestoneRow(*milestones, "M4", "All M4 pages complete", "Done", scale);
  addMilestoneRow(*milestones, "M5", "Polish, consistency, and recovery", "Done", scale);
  addMilestoneRow(*milestones, "M6a", "Window rules", "Done", scale);

  if (m_showAdvanced) {
    Flex* build = addSection(*page, "Build details", scale);
    addStatusRow(*build, "UI library", "Noctalia noctalia-ui 5.6.0 (vendored)", scale);
    addStatusRow(*build, "App ID", "dev.noctalia.UmbrielSettings", scale);
    addStatusRow(*build, "Binary", std::format("umbriel-settings {}", UMBRIEL_SETTINGS_VERSION), scale);
    addStatusRow(*build, "Asset root", m_assets.appRoot.string(), scale, true);
  }

  return page;
}

umbriel::General SettingsWindow::generalValues() const {
  return m_state.general.value_or(umbriel::General{});
}

bool SettingsWindow::effectiveGeneralBool(std::string_view path, bool fallback) const {
  if (const toml::node* node = m_store.get(path); node != nullptr && node->is_boolean()) {
    return node->value<bool>().value_or(fallback);
  }

  const umbriel::General general = generalValues();
  if (path == "general.xwayland") {
    return general.xwayland;
  }
  if (path == "general.xwayland_native_resolution") {
    return general.xwaylandNativeResolution;
  }
  if (path == "general.xwayland_xsettings") {
    return general.xwaylandXsettings;
  }
  if (path == "general.nvidia_sync_workaround") {
    return general.nvidiaSyncWorkaround;
  }
  if (path == "general.show_cheatsheet") {
    return general.showCheatsheet;
  }
  if (path == "general.focus_on_activate") {
    return general.focusOnActivate;
  }
  if (path == "general.attach_modal_dialogs") {
    return general.attachModalDialogs;
  }
  if (path == "general.honor_restored_maximize") {
    return general.honorRestoredMaximize;
  }
  return fallback;
}

std::optional<std::string> SettingsWindow::effectiveModKey() const {
  if (const toml::node* node = m_store.get("general.mod_key"); node != nullptr) {
    if (node->is_string()) {
      return node->value<std::string>();
    }
    return std::nullopt;
  }

  const umbriel::General general = generalValues();
  return general.modKey;
}

void SettingsWindow::setGeneralBool(std::string_view path, bool value) {
  if (!m_store.loaded()) {
    return;
  }
  m_store.setBool(path, value);
  m_applyNotice.clear();
  m_applyNoticeError = false;
  requestRebuild();
}

void SettingsWindow::setModKey(std::string_view value) {
  if (!m_store.loaded()) {
    return;
  }
  if (value.empty()) {
    (void)m_store.remove("general.mod_key");
  } else {
    m_store.setString("general.mod_key", value);
  }
  m_applyNotice.clear();
  m_applyNoticeError = false;
  m_keybindModKey = effectiveModKey().value_or("Super");
  reloadKeybinds();
  requestRebuild();
}

void SettingsWindow::resetGeneralPage() {
  if (!m_store.loaded()) {
    return;
  }
  static constexpr std::string_view kPaths[] = {
      "general.mod_key",
      "general.xwayland",
      "general.xwayland_native_resolution",
      "general.xwayland_xsettings",
      "general.nvidia_sync_workaround",
      "general.show_cheatsheet",
      "general.focus_on_activate",
      "general.attach_modal_dialogs",
      "general.honor_restored_maximize",
  };
  for (const std::string_view path : kPaths) {
    (void)m_store.remove(path);
  }
  m_applyNotice = "General overrides are staged for removal. Review and press Apply.";
  m_applyNoticeError = false;
  requestRebuild();
}

bool SettingsWindow::hasPendingChanges() const {
  if (!m_store.loaded()) {
    return false;
  }
  return m_store.dirty() || m_icons.dirty() || m_cursorDraft.dirty() || m_defaultApps.dirty();
}

void SettingsWindow::reloadIconThemes() {
  m_iconThemes = icon_theme::discover(xdg::iconBaseDirs());
  m_iconThemesLoaded = true;
  m_iconsError = m_iconThemes.empty() ? "No icon themes were found in the XDG icon directories." : "";
  syncIconDraft();
}

void SettingsWindow::syncIconDraft() {
  if (m_icons.dirty()) {
    return;
  }
  const icons::EffectiveTheme effective = icons::effectiveTheme(m_iconThemes);
  m_icons.theme = effective.theme;
  m_icons.loadedTheme = effective.theme;
  m_icons.resetRequested = false;
}

void SettingsWindow::resetIconsPage() {
  m_icons.reset();
  m_applyNotice = "Icon overrides are staged for removal. Review and press Apply.";
  m_applyNoticeError = false;
  requestRebuild();
}

void SettingsWindow::reloadCursorThemes() {
  m_cursorThemes = cursor_theme::discover(xdg::cursorSearchDirs());
  m_cursorThemesLoaded = true;
  m_cursorError = m_cursorThemes.empty() ? "No cursor themes were found in the Xcursor directories." : "";
  syncCursorDraft();
}

void SettingsWindow::syncCursorDraft() {
  if (m_cursorDraft.dirty()) {
    return;
  }
  const cursors::Effective effective = cursors::effective(m_store, m_state);
  m_cursorDraft.theme = effective.theme;
  m_cursorDraft.size = std::clamp(effective.size, 1, 512);
  m_cursorDraft.loadedTheme = effective.theme;
  m_cursorDraft.loadedSize = m_cursorDraft.size;
  m_cursorDraft.resetTheme = false;
  m_cursorDraft.resetAll = false;
}

void SettingsWindow::resetCursorsPage() {
  m_cursorDraft.resetAllValues();
  m_applyNotice = "Cursor overrides are staged for removal. Review and press Apply.";
  m_applyNoticeError = false;
  requestRebuild();
}

void SettingsWindow::reloadAppCatalog() {
  m_appCatalog = desktop_entry::discover(applicationDirs());
  m_appsLoaded = true;
  m_appsError = m_appCatalog.apps.empty() ? "No desktop entries were found in the XDG application directories." : "";
  syncDefaultAppsDraft();
}

void SettingsWindow::syncDefaultAppsDraft() {
  if (m_defaultApps.dirty()) {
    return;
  }
  m_defaultApps = default_apps::load();
}

void SettingsWindow::resetDefaultAppsPage() {
  m_defaultApps.reset();
  m_applyNotice = "Default application overrides are staged for removal. Review and press Apply.";
  m_applyNoticeError = false;
  requestRebuild();
}

void SettingsWindow::loadSchema() {
  m_schema = {};
  m_schemaError.clear();
  m_appearanceError.clear();
  m_appearanceSnapshot = {};
  m_inputError.clear();
  m_inputSnapshot = {};
  m_layoutError.clear();
  m_layoutSnapshot = {};
  m_outputError.clear();
  m_outputSnapshot = {};
  clearAdvancedCaches();

  schema::Result result = schema::load();
  if (!result.ok()) {
    m_schemaError = result.error;
    return;
  }
  m_schema = std::move(result.catalog);
  refreshAppearance();
  refreshInput();
  refreshLayout();
  refreshOutputLayout();
}

void SettingsWindow::refreshAppearance() {
  schema_values::Snapshot snapshot = schema_values::loadSection("appearance");
  if (!snapshot.ok()) {
    m_appearanceError = snapshot.error;
    m_appearanceSnapshot = {};
    return;
  }
  m_appearanceError.clear();
  m_appearanceSnapshot = std::move(snapshot);
}

void SettingsWindow::captureAppearanceBaseline() {
  m_appearanceBaseline = schema_values::captureManagedValues(m_store, m_schema, "appearance");
}

void SettingsWindow::resetAppearancePage() {
  const std::size_t removed = schema_values::resetAppearance(m_store, m_schema);
  m_applyNotice = removed > 0
      ? "Appearance overrides are staged for removal. Review and press Apply."
      : "No managed Appearance keys were present to remove.";
  m_applyNoticeError = false;
  requestRebuild();
}

void SettingsWindow::refreshInput() {
  schema_values::Snapshot snapshot = schema_values::loadSection("input");
  if (!snapshot.ok()) {
    m_inputError = snapshot.error;
    m_inputSnapshot = {};
    return;
  }
  m_inputError.clear();
  m_inputSnapshot = std::move(snapshot);
}

void SettingsWindow::captureInputBaseline() {
  m_inputBaseline = schema_values::captureManagedValues(m_store, m_schema, "input");
}

void SettingsWindow::resetInputPage() {
  const std::size_t removed = schema_values::resetInput(m_store, m_schema);
  m_applyNotice = removed > 0
      ? "Input overrides are staged for removal. Review and press Apply."
      : "No managed Input keys were present to remove.";
  m_applyNoticeError = false;
  requestRebuild();
}

void SettingsWindow::refreshLayout() {
  schema_values::Snapshot merged;
  merged.section = "layout";
  std::string errors;
  for (const std::string_view section : {"layout", "workspaces", "overview"}) {
    schema_values::Snapshot snapshot = schema_values::loadSection(section);
    if (!snapshot.ok()) {
      if (!errors.empty()) {
        errors += '\n';
      }
      errors += snapshot.error;
      continue;
    }
    for (auto& [path, value] : snapshot.values) {
      merged.values.emplace(std::move(path), std::move(value));
    }
  }
  if (errors.empty()) {
    m_layoutError.clear();
  } else {
    m_layoutError = std::move(errors);
  }
  m_layoutSnapshot = std::move(merged);
}

void SettingsWindow::captureLayoutBaseline() {
  m_layoutBaseline.clear();
  for (const std::string_view section : {"layout", "workspaces", "overview"}) {
    const auto values = schema_values::captureManagedValues(m_store, m_schema, section);
    m_layoutBaseline.insert(values.begin(), values.end());
  }
}

void SettingsWindow::refreshOutputLayout() {
  schema_values::Snapshot snapshot = schema_values::loadOptionalSection("output");
  if (!snapshot.ok()) {
    m_outputError = snapshot.error;
    m_outputSnapshot = {};
    return;
  }
  m_outputError.clear();
  m_outputSnapshot = std::move(snapshot);
}

void SettingsWindow::captureOutputLayoutBaseline() {
  m_outputBaseline.clear();
  for (const umbriel::Output& output : m_state.outputs) {
    for (const std::string_view key :
         {"layout.mode", "layout.scrolling.default_extent_fraction", "workspace_axis", "cyclic_workspaces"}) {
      const std::string path = "output." + output.name + "." + std::string(key);
      if (const toml::node* node = m_store.get(path); node != nullptr) {
        m_outputBaseline.emplace(path, schema_values::tomlToJson(*node));
      }
    }
  }
}

void SettingsWindow::refreshWorkspaces() {
  m_workspaces = workspaces::query();
  m_workspacesError = m_workspaces.error;
}

void SettingsWindow::refreshWorkspaceRules() {
  m_workspaceRules = workspace_rules::load(m_store);
  m_workspaceRulesError = m_workspaceRules.error;
}

void SettingsWindow::refreshWindowRules() {
  m_windowRules = window_rules::load(m_store);
  m_windowRulesError = m_windowRules.error;
}

void SettingsWindow::refreshWindowRuleWindows() {
  window_rules::WindowList list = window_rules::listWindows();
  m_windowRuleWindows = std::move(list.windows);
  m_windowRuleWindowsError = std::move(list.error);
  m_windowRuleUsableAreas = window_rules::listUsableAreas();
}

void SettingsWindow::loadAdvancedSection(std::string_view section) {
  const std::string key(section);
  if (m_advancedSnapshots.contains(key) || m_advancedErrors.contains(key)) {
    return;
  }
  schema_values::Snapshot snapshot = schema_values::loadSection(section);
  if (!snapshot.ok()) {
    m_advancedErrors.emplace(key, snapshot.error);
    return;
  }
  m_advancedSnapshots.emplace(key, std::move(snapshot));
}

void SettingsWindow::clearAdvancedCaches() {
  m_advancedSnapshots.clear();
  m_advancedErrors.clear();
}

void SettingsWindow::captureAdvancedBaseline() {
  m_advancedBaseline = schema_values::captureManagedValues(m_store, m_schema, "");
}

void SettingsWindow::resetLayoutPage() {
  std::vector<std::string> outputs;
  outputs.reserve(m_state.outputs.size());
  for (const umbriel::Output& output : m_state.outputs) {
    outputs.push_back(output.name);
  }
  const std::size_t removed = schema_values::resetLayout(m_store, m_schema, outputs);
  m_workspaceRuleDraft.reset();
  m_workspaceRuleEditKey.clear();
  m_workspaceRuleError.clear();
  refreshWorkspaceRules();
  m_applyNotice = removed > 0
      ? "Layout overrides and managed workspace rules are staged for removal. Review and press Apply."
      : "No managed Layout keys were present to remove.";
  m_applyNoticeError = false;
  requestRebuild();
}

void SettingsWindow::resetWindowRules() {
  window_rules::setManagedRules(m_store, {});
  m_windowRules.managed.clear();
  m_windowRuleDraft.reset();
  m_windowRuleEditIndex.reset();
  m_windowRuleEditFingerprint.clear();
  m_windowRuleError.clear();
  m_windowRulePickerOpen = false;
  m_windowRuleWindows.clear();
  m_windowRuleWindowsError.clear();
  m_windowRuleCaptureNotice.clear();
  refreshWindowRules();
  m_applyNotice = "Managed window rules are staged for removal. Review and press Apply.";
  m_applyNoticeError = false;
  requestRebuild();
}

void SettingsWindow::refreshHotCorners() {
  schema_values::Snapshot snapshot = schema_values::loadSection("hot_corners");
  if (!snapshot.ok()) {
    m_hotCornersError = snapshot.error;
    m_hotCornersSnapshot = {};
    return;
  }
  m_hotCornersError.clear();
  m_hotCornersSnapshot = std::move(snapshot);
}

void SettingsWindow::captureHotCornersBaseline() {
  m_hotCornersBaseline = schema_values::captureManagedValues(m_store, m_schema, "hot_corners");
}

void SettingsWindow::resetHotCornersPage() {
  const std::size_t removed = schema_values::resetHotCorners(m_store, m_schema);
  m_applyNotice = removed > 0
      ? "Hot corner overrides are staged for removal. Review and press Apply."
      : "No managed Hot Corner keys were present to remove.";
  m_applyNoticeError = false;
  requestRebuild();
}

void SettingsWindow::refreshAutostart() {
  schema_values::Snapshot snapshot = schema_values::loadSection("general");
  if (!snapshot.ok()) {
    m_autostartError = snapshot.error;
    m_autostartSnapshot = {};
    return;
  }
  m_autostartError.clear();
  m_autostartSnapshot = std::move(snapshot);
}

void SettingsWindow::captureAutostartBaseline() {
  m_autostartBaseline.reset();
  if (const toml::node* node = m_store.get("general.autostart"); node != nullptr) {
    nlohmann::json value = schema_values::tomlToJson(*node);
    if (!value.is_null()) {
      m_autostartBaseline = std::move(value);
    }
  }
}

void SettingsWindow::resetAutostartPage() {
  const std::size_t removed = schema_values::resetAutostart(m_store);
  m_applyNotice = removed > 0
      ? "Autostart is staged to return to the inherited list. Review and press Apply."
      : "No managed Autostart list was present to remove.";
  m_applyNoticeError = false;
  requestRebuild();
}

void SettingsWindow::discardChanges() {
  m_store.discard();
  m_icons.discard();
  m_cursorDraft.discard();
  m_defaultApps.discard();
  m_workspaceRuleDraft.reset();
  m_workspaceRuleEditKey.clear();
  m_workspaceRuleError.clear();
  m_windowRuleDraft.reset();
  m_windowRuleEditIndex.reset();
  m_windowRuleEditFingerprint.clear();
  m_windowRuleError.clear();
  m_windowRulePickerOpen = false;
  m_windowRuleWindows.clear();
  m_windowRuleWindowsError.clear();
  m_windowRuleCaptureNotice.clear();
  refreshWorkspaceRules();
  refreshWindowRules();
  m_applyNotice.clear();
  m_applyNoticeError = false;
  if (!m_store.loadError().empty()) {
    m_applyNotice = m_store.loadError();
    m_applyNoticeError = true;
  }
  reloadKeybinds();
  requestRebuild();
}

void SettingsWindow::reloadManagedStore() {
  m_store.setPath(m_state.managedPath);
  std::string error;
  if (!m_store.load(&error)) {
    m_storeError = error.empty() ? m_store.loadError() : error;
    m_applyNotice = m_storeError.empty() ? "Could not load the managed settings file." : m_storeError;
    m_applyNoticeError = true;
    requestRebuild();
    return;
  }
  m_storeError.clear();
  m_applyNotice = "Reloaded the managed settings file.";
  m_applyNoticeError = false;

  m_keybindModKey = effectiveModKey().value_or("Super");
  loadSchema();
  captureAppearanceBaseline();
  captureInputBaseline();
  captureLayoutBaseline();
  captureOutputLayoutBaseline();
  reloadKeybinds();
  refreshWorkspaceRules();
  refreshWindowRules();
  syncCursorDraft();
  captureAdvancedBaseline();
  refreshHotCorners();
  captureHotCornersBaseline();
  refreshAutostart();
  captureAutostartBaseline();
  requestRebuild();
}

void SettingsWindow::reloadConfiguration() {
  if (m_windowRuleDraft.has_value()) {
    m_applyNotice = "Save or cancel the window rule editor before reloading the configuration.";
    m_applyNoticeError = false;
    requestRebuild();
    return;
  }
  if (m_workspaceRuleDraft.has_value()) {
    m_applyNotice = "Save or cancel the workspace rule editor before reloading the configuration.";
    m_applyNoticeError = false;
    requestRebuild();
    return;
  }
  if (hasPendingChanges()) {
    m_applyNotice = "Apply or discard unapplied edits before reloading the configuration.";
    m_applyNoticeError = false;
    requestRebuild();
    return;
  }

  m_state = umbriel::query(m_state.configPath);
  app::installPalette(m_state);
  reloadManagedStore();
  // reloadManagedStore() reports its own error when the managed file fails.
  if (m_store.loaded()) {
    m_applyNotice = m_state.umbrielFound
        ? "Reloaded config.toml and the managed settings file from disk."
        : "Reloaded config.toml, but the umbriel command was not found.";
    m_applyNoticeError = false;
  }
  reloadIconThemes();
  reloadCursorThemes();
  reloadAppCatalog();
  refreshWorkspaces();
  requestRebuild();
}

void SettingsWindow::applyChanges() {
  if (m_windowRuleDraft.has_value()) {
    m_applyNotice = "Save or cancel the window rule editor before applying.";
    m_applyNoticeError = true;
    requestRebuild();
    return;
  }
  if (m_workspaceRuleDraft.has_value()) {
    m_applyNotice = "Save or cancel the workspace rule editor before applying.";
    m_applyNoticeError = true;
    requestRebuild();
    return;
  }
  if (!hasPendingChanges()) {
    return;
  }
  if (m_store.dirty() && !m_store.loaded()) {
    m_applyNotice = m_storeError.empty() ? "The managed settings file is not loaded." : m_storeError;
    m_applyNoticeError = true;
    requestRebuild();
    return;
  }

  const bool hadIcons = m_icons.dirty();
  const bool hadCursors = m_cursorDraft.dirty();
  const bool hadDefaults = m_defaultApps.dirty();
  const std::size_t defaultChanges = hadDefaults ? default_apps::changedCategoryCount(m_defaultApps) : 0;
  m_applyNotice.clear();
  m_applyNoticeError = false;

  if (hadIcons) {
    if (const std::optional<std::string> error = icons::validate(m_icons, m_iconThemes); error.has_value()) {
      m_applyNotice = *error;
      m_applyNoticeError = true;
      requestRebuild();
      return;
    }
  }
  if (hadCursors) {
    if (const std::optional<std::string> error = cursors::validate(m_cursorDraft, m_cursorThemes);
        error.has_value()) {
      m_applyNotice = *error;
      m_applyNoticeError = true;
      requestRebuild();
      return;
    }
  }
  if (hadDefaults) {
    if (const std::optional<std::string> error = default_apps::validate(m_defaultApps, m_appCatalog);
        error.has_value()) {
      m_applyNotice = *error;
      m_applyNoticeError = true;
      requestRebuild();
      return;
    }
  }
  if (hadCursors) {
    cursors::applyToStore(m_store, m_cursorDraft);
  }

  if (m_store.dirty()) {
    const settings::ApplyResult validation =
        settings::validateManagedSettings(m_state.configPath, m_state.managedPath, m_store.serialize());
    if (!validation.ok) {
      m_applyNotice = validation.error;
      m_applyNoticeError = true;
      kLog.warn("validation failed: {}", validation.error);
      requestRebuild();
      return;
    }
  }

  std::vector<settings::FileEdit> externalEdits;
  if (hadIcons) {
    const std::vector<settings::FileEdit> edits = icons::fileEdits(m_icons);
    externalEdits.insert(externalEdits.end(), edits.begin(), edits.end());
  }
  if (hadCursors) {
    const std::vector<settings::FileEdit> edits = cursors::fileEdits(m_cursorDraft);
    externalEdits.insert(externalEdits.end(), edits.begin(), edits.end());
  }
  if (hadDefaults) {
    const std::vector<settings::FileEdit> edits = default_apps::fileEdits(m_defaultApps, m_appCatalog);
    externalEdits.insert(externalEdits.end(), edits.begin(), edits.end());
  }

  std::vector<std::filesystem::path> written;
  if (!externalEdits.empty()) {
    const settings::FileEditResult fileEdits = settings::applyFileEdits(externalEdits);
    if (!fileEdits.ok) {
      std::string message = fileEdits.error;
      if (!fileEdits.written.empty()) {
        message += "\nExternal writes already completed:";
        for (const std::filesystem::path& path : fileEdits.written) {
          message += "\n  " + path.string();
        }
      }
      message += "\nManaged TOML was not published.";
      m_applyNotice = std::move(message);
      m_applyNoticeError = true;
      kLog.warn("external theme edits failed: {}", fileEdits.error);
      requestRebuild();
      return;
    }
    written = fileEdits.written;
  }

  std::string warnings;
  const auto applyGsettings = [&warnings](const std::vector<gsettings::Edit>& edits) {
    for (const gsettings::Edit& edit : edits) {
      const gsettings::Result result = edit.isInt
          ? gsettings::applyInt(edit.schema, edit.key, edit.intValue)
          : gsettings::applyString(edit.schema, edit.key, edit.value);
      if (!result.ok) {
        if (!warnings.empty()) {
          warnings += '\n';
        }
        warnings += result.error;
      }
    }
  };
  if (hadIcons) {
    applyGsettings(icons::gsettingsEdits(m_icons));
  }
  if (hadCursors) {
    applyGsettings(cursors::gsettingsEdits(m_cursorDraft));
  }

  bool published = false;
  bool includeChanged = false;
  bool reloadFailed = false;
  bool storeReloadFailed = false;
  std::string publishError;
  std::string storeReloadError;
  if (m_store.dirty()) {
    const settings::ApplyResult result =
        settings::publishManagedSettings(m_state.configPath, m_state.managedPath, m_store.serialize());
    published = result.managedWritten;
    includeChanged = result.includeChanged;
    reloadFailed = result.reloadFailed;
    if (!result.ok) {
      publishError = result.error;
    }
    if (!published) {
      std::string message = result.error;
      if (!written.empty()) {
        message += "\nExternal writes already completed:";
        for (const std::filesystem::path& path : written) {
          message += "\n  " + path.string();
        }
      }
      if (!warnings.empty()) {
        message += "\nGSettings warnings:\n" + warnings;
      }
      message += "\nManaged TOML remains staged; external writes already happened.";
      m_applyNotice = std::move(message);
      m_applyNoticeError = true;
      kLog.warn("apply failed: {}", result.error);
      requestRebuild();
      return;
    }

    m_store.markSaved();
    m_state = umbriel::query(m_state.configPath);
    m_store.setPath(m_state.managedPath);
    if (!m_store.load(&m_storeError)) {
      storeReloadFailed = true;
      storeReloadError = m_storeError.empty() ? m_store.loadError() : m_storeError;
    } else {
      m_keybindModKey = effectiveModKey().value_or("Super");
      reloadKeybinds();
      refreshAppearance();
      captureAppearanceBaseline();
      refreshInput();
      captureInputBaseline();
      refreshLayout();
      captureLayoutBaseline();
      refreshOutputLayout();
      captureOutputLayoutBaseline();
      refreshWorkspaces();
      refreshWorkspaceRules();
      refreshWindowRules();
      clearAdvancedCaches();
      captureAdvancedBaseline();
      refreshHotCorners();
      captureHotCornersBaseline();
      refreshAutostart();
      captureAutostartBaseline();
    }
  }

  if (hadIcons) {
    m_icons.markApplied();
  }
  if (hadCursors) {
    m_cursorDraft.markApplied();
  }
  if (hadDefaults) {
    m_defaultApps.markApplied();
  }

  if (!publishError.empty() || storeReloadFailed) {
    std::string message;
    if (storeReloadFailed) {
      message = "Managed TOML was published, but the managed settings file could not be reloaded: "
          + storeReloadError;
      if (!publishError.empty()) {
        message += "\n" + publishError;
      }
    } else {
      message = publishError;
      message += reloadFailed
          ? "\nManaged TOML was published, but Umbriel reload failed."
          : "\nManaged TOML was published, but the optional include or another apply step failed.";
    }
    if (!written.empty()) {
      message += "\nExternal writes already completed:";
      for (const std::filesystem::path& path : written) {
        message += "\n  " + path.string();
      }
    }
    if (!warnings.empty()) {
      message += "\nGSettings warnings:\n" + warnings;
    }
    message += "\nNo rollback was attempted.";
    m_applyNotice = std::move(message);
    m_applyNoticeError = true;
    kLog.warn("apply completed partially: {}", m_applyNotice);
    requestRebuild();
    return;
  }

  std::string message;
  if (published) {
    message = includeChanged ? "Applied. The optional include was added to config.toml." : "Applied and reloaded.";
  } else if (hadDefaults && !hadIcons && !hadCursors) {
    message = "Applied default application changes.";
  } else if (hadDefaults) {
    message = "Applied theme and default application changes.";
  } else if (hadIcons && hadCursors) {
    message = "Applied icon and cursor theme changes.";
  } else if (hadCursors) {
    message = "Applied cursor theme changes.";
  } else {
    message = "Applied icon theme changes.";
  }
  if (hadDefaults) {
    message += "\nDefault apps: " + std::to_string(defaultChanges) + " categories updated.";
  }
  if (!written.empty()) {
    message += "\nWrote:";
    for (const std::filesystem::path& path : written) {
      message += "\n  " + path.string();
    }
  }
  if (!warnings.empty()) {
    message += "\nWarnings:\n" + warnings;
  }
  m_applyNotice = std::move(message);
  m_applyNoticeError = false;
  kLog.info("settings applied (includeChanged={})", includeChanged);
  requestRebuild();
}

void SettingsWindow::addGeneralNotice(Flex& parent, float scale) {
  if (m_applyNotice.empty() && m_store.loaded()) {
    return;
  }
  const std::string loadError =
      !m_storeError.empty() ? m_storeError : m_store.loadError();
  const std::string message = m_applyNotice.empty() ? loadError : m_applyNotice;
  if (message.empty() && m_store.loaded()) {
    return;
  }
  const bool loadFailure = !m_store.loaded();
  const bool error = m_applyNoticeError || loadFailure;
  auto notice = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceXs * scale,
      .padding = Style::spaceMd * scale,
      .fill = error ? colorSpecFromRole(ColorRole::ErrorContainer, 0.55F)
                    : colorSpecFromRole(ColorRole::PrimaryContainer, 0.45F),
      .radius = Style::scaledRadiusMd(scale),
      .border = error ? colorSpecFromRole(ColorRole::Error, 0.55F)
                      : colorSpecFromRole(ColorRole::Primary, 0.35F),
      .borderWidth = Style::borderWidth,
  });
  notice->addChild(makeLabel(
      loadFailure ? "Could not load the managed settings file"
                  : m_applyNoticeError ? "Could not apply changes" : "Settings status",
      Style::fontSizeBody * scale,
      error ? colorSpecFromRole(ColorRole::OnErrorContainer)
            : colorSpecFromRole(ColorRole::OnPrimaryContainer),
      FontWeight::Bold
  ));
  notice->addChild(makeLabel(
      message, Style::fontSizeCaption * scale,
      error ? colorSpecFromRole(ColorRole::OnErrorContainer)
            : colorSpecFromRole(ColorRole::OnPrimaryContainer)
  ));
  if (loadFailure) {
    auto actions = ui::row({
        .align = FlexAlign::Center,
        .gap = Style::spaceSm * scale,
        .fillWidth = true,
    });
    actions->addChild(ui::spacer());
    actions->addChild(ui::button({
        .text = "Reload",
        .fontSize = Style::fontSizeCaption * scale,
        .variant = ButtonVariant::Primary,
        .minHeight = Style::controlHeightSm * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceMd * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = [this]() { reloadManagedStore(); },
    }));
    notice->addChild(std::move(actions));
  }
  parent.addChild(std::move(notice));
}

void SettingsWindow::addGeneralToggle(
    Flex& parent, std::string_view path, std::string_view title, std::string_view description, bool value, float scale
) {
  const bool overridden = m_store.contains(path);

  auto row = ui::row({
      .align = FlexAlign::Center,
      .justify = FlexJustify::Start,
      .gap = Style::spaceMd * scale,
      .fillWidth = true,
  });

  auto text = ui::column({
      .align = FlexAlign::Stretch,
      .gap = 2.0F * scale,
      .flexGrow = 1.0F,
  });
  auto titleRow = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceXs * scale,
  });
  titleRow->addChild(makeLabel(
      title, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
  ));
  if (overridden) {
    titleRow->addChild(makeBadge(
        "Override", colorSpecFromRole(ColorRole::Primary, 0.16F), colorSpecFromRole(ColorRole::Primary), scale
    ));
  }
  text->addChild(std::move(titleRow));
  text->addChild(makeLabel(
      description, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  row->addChild(std::move(text));

  if (overridden) {
    row->addChild(ui::button({
        .text = "Reset",
        .fontSize = Style::fontSizeMini * scale,
        .variant = ButtonVariant::Ghost,
        .minHeight = Style::controlHeightSm * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceSm * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = [this, path = std::string(path)]() {
          (void)m_store.remove(path);
          m_applyNotice.clear();
          m_applyNoticeError = false;
          requestRebuild();
        },
    }));
  }

  row->addChild(ui::toggle({
      .checked = value,
      .enabled = m_store.loaded(),
      .scale = scale,
      .onChange = [this, path = std::string(path)](bool checked) { setGeneralBool(path, checked); },
  }));
  parent.addChild(std::move(row));
}

std::unique_ptr<Node> SettingsWindow::buildGeneralPage(Renderer& renderer, float scale) {
  auto page = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceMd * scale,
  });

  addGeneralNotice(*page, scale);

  page->addChild(buildPageHero(
      "adjustments", "General",
      "Session defaults that Umbriel reads at startup or on reload. Changes are staged here, validated with "
      "`umbriel config validate`, then written to the managed override file.",
      scale
  ));

  Flex* compositor = addSection(*page, "Compositor", scale);

  {
    const bool overridden = m_store.contains("general.mod_key");
    const std::optional<std::string> modKey = effectiveModKey();
    std::size_t selected = 0;
    if (modKey.has_value() && !modKey->empty()) {
      selected = StringUtils::equalsInsensitive(*modKey, "alt") ? 2 : 1;
    }

    auto row = ui::row({
        .align = FlexAlign::Center,
        .justify = FlexJustify::Start,
        .gap = Style::spaceMd * scale,
        .fillWidth = true,
    });
    auto text = ui::column({
        .align = FlexAlign::Stretch,
        .gap = 2.0F * scale,
        .flexGrow = 1.0F,
    });
    auto titleRow = ui::row({
        .align = FlexAlign::Center,
        .gap = Style::spaceXs * scale,
    });
    titleRow->addChild(makeLabel(
        "Modifier key", Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
    ));
    if (overridden) {
      titleRow->addChild(makeBadge(
          "Override", colorSpecFromRole(ColorRole::Primary, 0.16F), colorSpecFromRole(ColorRole::Primary), scale
      ));
    }
    text->addChild(std::move(titleRow));
    text->addChild(makeLabel(
        "The key represented by Mod in keybinds. Automatic removes the managed override and follows the "
        "base config or Umbriel's default.",
        Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    row->addChild(std::move(text));

    if (overridden) {
      row->addChild(ui::button({
          .text = "Reset",
          .fontSize = Style::fontSizeMini * scale,
          .variant = ButtonVariant::Ghost,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick = [this]() { setModKey({}); },
      }));
    }

    row->addChild(ui::segmented({
        .options = std::vector<ui::SegmentedOption>{
            {.label = "Automatic"},
            {.label = "Super"},
            {.label = "Alt"},
        },
        .selectedIndex = selected,
        .fontSize = Style::fontSizeCaption * scale,
        .scale = scale,
        .compact = true,
        .enabled = m_store.loaded(),
        .width = 240.0F * scale,
        .onChange = [this](std::size_t index) {
          setModKey(index == 0 ? std::string_view{} : index == 1 ? std::string_view("Super") : std::string_view("Alt"));
        },
    }));
    compositor->addChild(std::move(row));
  }

  compositor->addChild(ui::separator({}));
  addGeneralToggle(
      *compositor, "general.xwayland", "Xwayland",
      "Start Xwayland lazily for X11 applications. Changes require a compositor restart.",
      effectiveGeneralBool("general.xwayland", true), scale
  );

  Flex* startup = addSection(*page, "Startup and focus", scale);
  addGeneralToggle(
      *startup, "general.show_cheatsheet", "Show keybind cheatsheet",
      "Open the cheatsheet when Umbriel starts.", effectiveGeneralBool("general.show_cheatsheet", true), scale
  );
  startup->addChild(ui::separator({}));
  addGeneralToggle(
      *startup, "general.focus_on_activate", "Focus on activation",
      "Let application activation requests focus and reveal their target window.",
      effectiveGeneralBool("general.focus_on_activate", false), scale
  );
  startup->addChild(ui::separator({}));
  addGeneralToggle(
      *startup, "general.attach_modal_dialogs", "Attach modal dialogs",
      "Keep dialogs on top of their parent window and move them together.",
      effectiveGeneralBool("general.attach_modal_dialogs", true), scale
  );
  startup->addChild(ui::separator({}));
  addGeneralToggle(
      *startup, "general.honor_restored_maximize", "Honor restored maximize",
      "Accept maximize requests made while a window is opening.",
      effectiveGeneralBool("general.honor_restored_maximize", false), scale
  );

  if (m_showAdvanced) {
    Flex* advanced = addSection(*page, "Xwayland and synchronization", scale);
    addGeneralToggle(
        *advanced, "general.xwayland_native_resolution", "Xwayland native resolution",
        "Show X11 applications the physical resolution on scaled outputs. Changes require a restart.",
        effectiveGeneralBool("general.xwayland_native_resolution", false), scale
    );
    advanced->addChild(ui::separator({}));
    addGeneralToggle(
        *advanced, "general.xwayland_xsettings", "Xwayland XSETTINGS",
        "Announce scale and cursor settings to X11 applications.",
        effectiveGeneralBool("general.xwayland_xsettings", true), scale
    );
    advanced->addChild(ui::separator({}));
    addGeneralToggle(
        *advanced, "general.nvidia_sync_workaround", "NVIDIA synchronization workaround",
        "Wait for GPU completion on composed NVIDIA outputs without explicit synchronization.",
        effectiveGeneralBool("general.nvidia_sync_workaround", true), scale
    );
  }

  Flex* integration = addSection(*page, "Configuration integration", scale);
  addStatusRow(*integration, "Managed file", m_state.managedPath.string(), scale, true);
  addStatusRow(
      *integration, "Optional include",
      m_state.includePresent ? "Present in config.toml" : "Will be added on Apply", scale
  );
  addStatusRow(
      *integration, "Unapplied edits", hasPendingChanges() ? "Yes" : "No", scale
  );
  integration->addChild(makeLabel(
      "Reset Page stages removal of every managed General key. Base configuration values then show through.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  auto actions = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  actions->addChild(ui::button({
      .text = "Reset Page",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = m_store.loaded(),
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { resetGeneralPage(); },
  }));
  actions->addChild(ui::spacer());
  actions->addChild(ui::button({
      .text = "Discard",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges(),
      .variant = ButtonVariant::Ghost,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { discardChanges(); },
  }));
  actions->addChild(ui::button({
      .text = "Apply",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges() && m_store.loaded(),
      .variant = ButtonVariant::Primary,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceMd * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { applyChanges(); },
  }));
  integration->addChild(std::move(actions));

  (void)renderer;
  return page;
}

void SettingsWindow::reloadKeybinds() {
  m_keybindModKey = effectiveModKey().value_or("Super");
  m_keybinds = keybinds::load(m_store, m_keybindModKey);
  if (!m_keybinds.error.empty()) {
    m_keybindNotice = m_keybinds.error;
    m_keybindNoticeError = true;
  }
}

void SettingsWindow::setKeybindRecording(bool recording) {
  if (recording) {
    ++m_keybindRecordingCount;
  } else if (m_keybindRecordingCount > 0) {
    --m_keybindRecordingCount;
  }

  if (m_keybindRecordingCount > 0 && m_shortcutInhibitor == nullptr && m_shortcuts != nullptr && m_surface != nullptr) {
    m_shortcutInhibitor = m_shortcuts->inhibit(m_surface->wlSurface());
    if (m_shortcutInhibitor == nullptr) {
      kLog.warn("keybind recorder is active without a shortcuts inhibitor");
    }
  } else if (m_keybindRecordingCount == 0 && m_shortcutInhibitor != nullptr && m_shortcuts != nullptr) {
    ShortcutsInhibit::destroy(m_shortcutInhibitor);
    m_shortcutInhibitor = nullptr;
  }
}

void SettingsWindow::addKeybindNotice(Flex& parent, float scale) {
  if (m_keybindNotice.empty()) {
    return;
  }
  auto notice = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceXs * scale,
      .padding = Style::spaceMd * scale,
      .fill = m_keybindNoticeError ? colorSpecFromRole(ColorRole::ErrorContainer, 0.55F)
                                   : colorSpecFromRole(ColorRole::PrimaryContainer, 0.45F),
      .radius = Style::scaledRadiusMd(scale),
      .border = m_keybindNoticeError ? colorSpecFromRole(ColorRole::Error, 0.55F)
                                     : colorSpecFromRole(ColorRole::Primary, 0.35F),
      .borderWidth = Style::borderWidth,
  });
  notice->addChild(makeLabel(
      m_keybindNoticeError ? "Keybind issue" : "Keybind status", Style::fontSizeBody * scale,
      m_keybindNoticeError ? colorSpecFromRole(ColorRole::OnErrorContainer)
                           : colorSpecFromRole(ColorRole::OnPrimaryContainer),
      FontWeight::Bold
  ));
  notice->addChild(makeLabel(
      m_keybindNotice, Style::fontSizeCaption * scale,
      m_keybindNoticeError ? colorSpecFromRole(ColorRole::OnErrorContainer)
                           : colorSpecFromRole(ColorRole::OnPrimaryContainer)
  ));
  parent.addChild(std::move(notice));
}

void SettingsWindow::addKeybind() {
  if (!m_store.loaded()) {
    return;
  }
  const std::string action = m_keybindActionInput != nullptr ? StringUtils::trim(m_keybindActionInput->value()) : "";
  if (!m_newKeybindChord.has_value()) {
    m_keybindNotice = "Record a chord first, then enter the action or command.";
    m_keybindNoticeError = true;
    requestRebuild();
    return;
  }
  if (action.empty()) {
    m_keybindNotice = "Enter an Umbriel action or a `spawn <command>` string.";
    m_keybindNoticeError = true;
    requestRebuild();
    return;
  }

  const std::string chord = keybinds::formatChord(*m_newKeybindChord, m_keybindModKey);
  const std::string canonical = keybinds::canonicalChord(chord, m_keybindModKey);
  for (const keybinds::Binding& binding : m_keybinds.bindings) {
    if (keybinds::canonicalChord(binding.chord, m_keybindModKey) == canonical) {
      m_keybindNotice = "That chord is already bound to " + keybinds::actionTitle(binding) + ".";
      m_keybindNoticeError = true;
      requestRebuild();
      return;
    }
  }

  keybinds::Binding binding;
  binding.chord = chord;
  binding.action = action;
  binding.managed = true;
  keybinds::writeBinding(m_store, binding);
  m_newKeybindChord.reset();
  m_newKeybindAction.clear();
  m_keybindNotice = "Keybind staged. Press Apply to write it to the managed settings file.";
  m_keybindNoticeError = false;
  reloadKeybinds();
  requestRebuild();
}

void SettingsWindow::commitKeybindAction(std::string_view chord, std::string_view action) {
  const std::string trimmed = StringUtils::trim(action);
  if (trimmed.empty()) {
    m_keybindNotice = "An action cannot be empty.";
    m_keybindNoticeError = true;
    requestRebuild();
    return;
  }

  const auto it = std::ranges::find_if(m_keybinds.bindings, [chord](const keybinds::Binding& binding) {
    return binding.chord == chord;
  });
  if (it == m_keybinds.bindings.end() || !it->managed || it->actionShadowed) {
    return;
  }

  keybinds::Binding updated = *it;
  updated.action = trimmed;
  updated.managed = true;
  keybinds::writeBinding(m_store, updated);
  m_editingKeybindChord.clear();
  m_editingKeybindAction.clear();
  m_keybindNotice = "Action staged. Press Apply to write it to the managed settings file.";
  m_keybindNoticeError = false;
  reloadKeybinds();
  requestRebuild();
}

void SettingsWindow::commitKeybindChord(const keybinds::Binding& binding, std::string_view newChord) {
  if (!binding.managed || !binding.keyboardEditable) {
    return;
  }
  const std::string formatted = StringUtils::trim(newChord);
  if (formatted.empty()) {
    return;
  }
  const std::string canonical = keybinds::canonicalChord(formatted, m_keybindModKey);
  for (const keybinds::Binding& other : m_keybinds.bindings) {
    if (other.chord == binding.chord) {
      continue;
    }
    if (keybinds::canonicalChord(other.chord, m_keybindModKey) == canonical) {
      m_keybindNotice = "That chord is already bound to " + keybinds::actionTitle(other) + ".";
      m_keybindNoticeError = true;
      requestRebuild();
      return;
    }
  }

  keybinds::removeBinding(m_store, binding.chord);
  keybinds::Binding updated = binding;
  updated.chord = formatted;
  updated.managed = true;
  keybinds::writeBinding(m_store, updated);
  m_keybindNotice = "Chord staged. Press Apply to write it to the managed settings file.";
  m_keybindNoticeError = false;
  reloadKeybinds();
  requestRebuild();
}

void SettingsWindow::deleteKeybind(std::string_view chord) {
  const auto it = std::ranges::find_if(m_keybinds.bindings, [chord](const keybinds::Binding& binding) {
    return binding.chord == chord;
  });
  if (it == m_keybinds.bindings.end() || !it->managed) {
    return;
  }
  keybinds::removeBinding(m_store, chord);
  m_keybindNotice = "Managed override removed. Press Apply to update the compositor.";
  m_keybindNoticeError = false;
  reloadKeybinds();
  requestRebuild();
}

std::unique_ptr<Node> SettingsWindow::buildAppearancePage(Renderer& renderer, float scale) {
  auto page = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceMd * scale,
  });

  addGeneralNotice(*page, scale);

  page->addChild(buildPageHero(
      "palette", "Appearance",
      "Window frame, blur, shadows, title bars, and tab bars are edited through Umbriel's runtime schema. "
      "Theme-owned colors are read from the active Umbriel theme and are not edited here.",
      scale
  ));

  const std::string query = m_searchQuery;
  const bool searching = !query.empty();
  const std::vector<const schema::Option*> appearanceLeaves = m_schema.leaves("appearance");
  std::set<std::string> curated;
  for (const schema_meta::Section& section : schema_meta::appearanceSections()) {
    for (const std::string& path : section.paths) {
      curated.insert(path);
    }
  }
  std::vector<const schema::Option*> additionalLeaves;
  for (const schema::Option* option : appearanceLeaves) {
    if (option != nullptr && !curated.contains(option->path)) {
      additionalLeaves.push_back(option);
    }
  }

  std::unordered_set<std::string>& expanded = m_pageExpandedSections[Page::Appearance];
  Flex* pillRow = nullptr;
  if (!searching) {
    pillRow = addPillRow(*page, scale);
  }

  const bool controlsEnabled =
      m_schemaError.empty() && m_appearanceError.empty() && m_store.loaded();
  const auto storeValueFor = [this](std::string_view path) -> std::optional<nlohmann::json> {
    if (const toml::node* node = m_store.get(path); node != nullptr) {
      nlohmann::json value = schema_values::tomlToJson(*node);
      if (!value.is_null()) {
        return value;
      }
    }
    return std::nullopt;
  };
  const auto baselineValueFor = [this](std::string_view path) -> std::optional<nlohmann::json> {
    const auto found = m_appearanceBaseline.find(std::string(path));
    return found == m_appearanceBaseline.end() ? std::nullopt : std::optional<nlohmann::json>(found->second);
  };
  const auto resolve = [&](const schema::Option& option) {
    return schema_values::resolveOrigin(
        option, storeValueFor(option.path), baselineValueFor(option.path), m_appearanceSnapshot.values
    );
  };

  std::size_t managedCount = 0;
  std::size_t pendingCount = 0;
  std::size_t inactiveCount = 0;
  for (const schema::Option* option : appearanceLeaves) {
    if (option == nullptr) {
      continue;
    }
    if (m_store.contains(option->path)) {
      ++managedCount;
    }
    switch (resolve(*option).origin) {
    case schema_values::Origin::PendingReset:
      ++pendingCount;
      break;
    case schema_values::Origin::NotActive:
      ++inactiveCount;
      break;
    default:
      break;
    }
  }

  if (!m_schemaError.empty() || !m_appearanceError.empty()) {
    const std::string error = !m_schemaError.empty() ? m_schemaError : m_appearanceError;
    auto notice = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * scale,
        .padding = Style::spaceMd * scale,
        .fill = colorSpecFromRole(ColorRole::ErrorContainer, 0.55F),
        .radius = Style::scaledRadiusMd(scale),
        .border = colorSpecFromRole(ColorRole::Error, 0.55F),
        .borderWidth = Style::borderWidth,
    });
    notice->addChild(makeLabel(
        m_schemaError.empty() ? "Appearance values unavailable" : "Appearance schema unavailable",
        Style::fontSizeBody * scale,
        colorSpecFromRole(ColorRole::OnErrorContainer), FontWeight::Bold
    ));
    notice->addChild(makeLabel(
        error, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnErrorContainer)
    ));
    page->addChild(std::move(notice));
  }

  const std::string schemaLabel = m_schemaError.empty()
      ? (m_schema.version.empty() ? std::string("Loaded") : m_schema.version
            + (m_schema.revision.empty() ? std::string{} : " · " + m_schema.revision))
      : std::string("Unavailable");
  Flex* status = addSection(*page, "Status", scale);
  addStatusRow(*status, "Schema", schemaLabel, scale, true);
  addStatusRow(
      *status, "Effective source", m_appearanceError.empty() ? "umbriel config get appearance --json"
                                                             : m_appearanceError,
      scale, true
  );
  addStatusRow(*status, "Appearance leaves", std::to_string(appearanceLeaves.size()), scale);
  addStatusRow(*status, "Managed", std::to_string(managedCount), scale);
  addStatusRow(*status, "Pending reset", std::to_string(pendingCount), scale);
  addStatusRow(*status, "Not active", std::to_string(inactiveCount), scale);
  auto statusActions = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  statusActions->addChild(ui::spacer());
  statusActions->addChild(ui::button({
      .text = "Refresh",
      .fontSize = Style::fontSizeCaption * scale,
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() {
        loadSchema();
        requestRebuild();
      },
  }));
  status->addChild(std::move(statusActions));
  status->addChild(makeLabel(
      "Managed values are written sparsely to umbriel-settings.toml. Inherited and Default rows show the "
      "effective value without writing it.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  const auto matches = [&query](const schema_meta::FieldMeta& meta, const schema::Option& option) {
    if (query.empty()) {
      return true;
    }
    return StringUtils::containsInsensitive(meta.label, query)
        || StringUtils::containsInsensitive(option.path, query)
        || StringUtils::containsInsensitive(meta.description, query);
  };
  const auto formatNumber = [](double value) {
    std::string text = std::format("{:.3F}", value);
    while (!text.empty() && text.back() == '0') {
      text.pop_back();
    }
    if (!text.empty() && text.back() == '.') {
      text.pop_back();
    }
    return text;
  };


  const auto stageValue = [this](std::string_view path, const nlohmann::json& value) {
    if (!m_store.loaded()) {
      return;
    }
    if (value.is_boolean()) {
      m_store.setBool(path, value.get<bool>());
    } else if (value.is_number_integer()) {
      m_store.setInt(path, value.get<int>());
    } else if (value.is_number()) {
      m_store.setDouble(path, value.get<double>());
    } else if (value.is_string()) {
      m_store.setString(path, value.get<std::string>());
    } else if (value.is_array()) {
      std::vector<std::string> items;
      for (const nlohmann::json& item : value) {
        if (item.is_string()) {
          items.push_back(item.get<std::string>());
        }
      }
      m_store.setStringArray(path, items);
    }
    m_applyNotice.clear();
    m_applyNoticeError = false;
    requestRebuild();
  };

  const auto addOptionRow = [&](Flex& body, const schema::Option& option, const schema_meta::FieldMeta& meta) {
    const schema_values::Resolution resolution = resolve(option);
    const bool canReset = resolution.origin == schema_values::Origin::Managed
        || resolution.origin == schema_values::Origin::PendingReset
        || resolution.origin == schema_values::Origin::NotActive;

    auto row = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * scale,
        .paddingV = Style::spaceSm * scale,
        .fillWidth = true,
    });
    auto titleRow = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * scale,
        .fillWidth = true,
    });
    titleRow->addChild(makeLabel(
        meta.label.empty() ? option.path : meta.label, Style::fontSizeBody * scale,
        colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
    ));
    addOriginBadges(*titleRow, resolution, scale);
    titleRow->addChild(ui::spacer());
    if (canReset) {
      titleRow->addChild(ui::button({
          .text = "Reset",
          .fontSize = Style::fontSizeMini * scale,
          .variant = ButtonVariant::Ghost,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick =
              [this, path = option.path]() {
                (void)m_store.remove(path);
                m_applyNotice.clear();
                m_applyNoticeError = false;
                requestRebuild();
              },
      }));
    }

    schema_form::Context context{
        .option = option,
        .value = resolution.hasValue ? &resolution.value : nullptr,
        .hasValue = resolution.hasValue,
        .managed = m_store.contains(option.path),
        .enabled = controlsEnabled,
        .scale = scale,
        .unit = meta.unit,
        .stage = [this, stageValue, path = option.path](const nlohmann::json& value) {
          stageValue(path, value);
        },
        .clear =
            [this, path = option.path]() {
              (void)m_store.remove(path);
              m_applyNotice.clear();
              m_applyNoticeError = false;
              requestRebuild();
            },
    };
    auto control = schema_form::buildControl(context);
    const bool inlineBool = isInlineBoolOption(option);
    if (inlineBool) {
      titleRow->addChild(std::move(control));
    }
    row->addChild(std::move(titleRow));

    std::string caption = option.path + "  ·  " + std::string(schema::kindName(option.kind));
    if (option.min.has_value() && option.max.has_value()) {
      caption += "  ·  range " + formatNumber(*option.min) + ".." + formatNumber(*option.max);
    }
    if (option.hasDefault) {
      caption += "  ·  default " + option.defaultValue.dump();
    }
    if (!option.format.empty()) {
      caption += "  ·  format " + option.format;
    }
    row->addChild(makeLabel(
        caption, Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    if (!meta.description.empty()) {
      row->addChild(makeLabel(
          meta.description, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
    }

    if (!inlineBool) {
      control->setFlexGrow(1.0F);
      auto controlRow = ui::row({
          .align = FlexAlign::Center,
          .gap = Style::spaceSm * scale,
          .fillWidth = true,
      });
      controlRow->addChild(std::move(control));
      row->addChild(std::move(controlRow));
    }

    body.addChild(std::move(row));
    body.addChild(ui::separator({}));
  };

  std::size_t visibleRows = 0;
  for (const schema_meta::Section& section : schema_meta::appearanceSections()) {
    Flex* body = nullptr;
    for (const std::string& path : section.paths) {
      const schema::Option* option = m_schema.find(path);
      if (option == nullptr) {
        continue;
      }
      const schema_meta::FieldMeta meta = schema_meta::fieldMeta(path);
      if (!matches(meta, *option)) {
        continue;
      }
      if (body == nullptr) {
        body = addPageSection(*page, pillRow, section.title, section.id, expanded, scale, !searching);
      }
      addOptionRow(*body, *option, meta);
      ++visibleRows;
    }
  }

  {
    Flex* additional = nullptr;
    for (const schema::Option* option : additionalLeaves) {
      const schema_meta::FieldMeta meta = schema_meta::autoMeta(option->path);
      if (!matches(meta, *option)) {
        continue;
      }
      if (additional == nullptr) {
        additional = addPageSection(*page, pillRow, "Additional", "additional", expanded, scale, !searching);
      }
      addOptionRow(*additional, *option, meta);
      ++visibleRows;
    }
  }
  hideEmptyPillRow(pillRow);

  if (visibleRows == 0 && m_schemaError.empty()) {
    Flex* empty = addSection(*page, "No appearance settings", scale);
    empty->addChild(makeLabel(
        query.empty() ? "No Appearance settings were found in the Umbriel schema."
                      : "No Appearance settings match \"" + query + "\".",
        Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
  }

  Flex* integration = addSection(*page, "Apply", scale);
  addStatusRow(*integration, "Unapplied edits", hasPendingChanges() ? "Yes" : "No", scale);
  integration->addChild(makeLabel(
      "Reset Page removes only appearance.* leaves from the managed file. colors.* remains theme-owned and is "
      "never edited here.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  auto actions = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  actions->addChild(ui::button({
      .text = "Reset Page",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = !m_schema.options.empty() && m_store.loaded(),
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { resetAppearancePage(); },
  }));
  actions->addChild(ui::spacer());
  actions->addChild(ui::button({
      .text = "Discard",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges(),
      .variant = ButtonVariant::Ghost,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { discardChanges(); },
  }));
  actions->addChild(ui::button({
      .text = "Apply",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges() && m_store.loaded(),
      .variant = ButtonVariant::Primary,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceMd * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { applyChanges(); },
  }));
  integration->addChild(std::move(actions));

  (void)renderer;
  return page;
}

std::unique_ptr<Node> SettingsWindow::buildInputPage(Renderer& renderer, float scale) {
  auto page = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceMd * scale,
  });

  addGeneralNotice(*page, scale);

  page->addChild(buildPageHero(
      "keyboard", "Input",
      "Keyboard, pointer, touchpad, tablet, touch, and cursor behavior come from Umbriel's runtime schema. "
      "Cursor theme and size live on the Cursors page; per-device overrides stay file-managed.",
      scale
  ));

  const bool controlsEnabled =
      m_schemaError.empty() && m_inputError.empty() && m_store.loaded();
  const auto storeValueFor = [this](std::string_view path) -> std::optional<nlohmann::json> {
    if (const toml::node* node = m_store.get(path); node != nullptr) {
      nlohmann::json value = schema_values::tomlToJson(*node);
      if (!value.is_null()) {
        return value;
      }
    }
    return std::nullopt;
  };
  const auto baselineValueFor = [this](std::string_view path) -> std::optional<nlohmann::json> {
    const auto found = m_inputBaseline.find(std::string(path));
    return found == m_inputBaseline.end() ? std::nullopt : std::optional<nlohmann::json>(found->second);
  };
  const auto resolve = [&](const schema::Option& option) {
    return schema_values::resolveOrigin(
        option, storeValueFor(option.path), baselineValueFor(option.path), m_inputSnapshot.values
    );
  };

  const auto isHidden = [](std::string_view path) {
    return path == "input.cursor.theme" || path == "input.cursor.size"
        || path == "input.touchpad.scroll_factor.horizontal"
        || path == "input.touchpad.scroll_factor.vertical";
  };
  std::vector<const schema::Option*> visibleLeaves;
  for (const schema::Option* option : m_schema.leaves("input")) {
    if (option != nullptr && !isHidden(option->path)) {
      visibleLeaves.push_back(option);
    }
  }

  const std::string query = m_searchQuery;
  const bool searching = !query.empty();
  std::set<std::string> curated;
  for (const schema_meta::Section& section : schema_meta::inputSections()) {
    for (const std::string& path : section.paths) {
      curated.insert(path);
    }
  }
  std::vector<const schema::Option*> additionalLeaves;
  for (const schema::Option* option : visibleLeaves) {
    if (!curated.contains(option->path)) {
      additionalLeaves.push_back(option);
    }
  }

  std::unordered_set<std::string>& expanded = m_pageExpandedSections[Page::Input];
  Flex* pillRow = nullptr;
  if (!searching) {
    pillRow = addPillRow(*page, scale);
  }

  std::size_t inputLeafCount = 0;
  for (const schema::Option* option : m_schema.leaves("input")) {
    if (option != nullptr && option->path != "input.cursor.theme" && option->path != "input.cursor.size") {
      ++inputLeafCount;
    }
  }

  std::size_t managedCount = 0;
  std::size_t pendingCount = 0;
  std::size_t inactiveCount = 0;
  for (const schema::Option* option : visibleLeaves) {
    if (m_store.contains(option->path)) {
      ++managedCount;
    }
    switch (resolve(*option).origin) {
    case schema_values::Origin::PendingReset:
      ++pendingCount;
      break;
    case schema_values::Origin::NotActive:
      ++inactiveCount;
      break;
    default:
      break;
    }
  }

  std::size_t deviceCount = 0;
  if (m_inputError.empty()) {
    const auto found = m_inputSnapshot.values.find("input.device");
    if (found != m_inputSnapshot.values.end() && found->second.is_array()) {
      deviceCount = found->second.size();
    }
  }

  if (!m_schemaError.empty() || !m_inputError.empty()) {
    const std::string error = !m_schemaError.empty() ? m_schemaError : m_inputError;
    auto notice = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * scale,
        .padding = Style::spaceMd * scale,
        .fill = colorSpecFromRole(ColorRole::ErrorContainer, 0.55F),
        .radius = Style::scaledRadiusMd(scale),
        .border = colorSpecFromRole(ColorRole::Error, 0.55F),
        .borderWidth = Style::borderWidth,
    });
    notice->addChild(makeLabel(
        m_schemaError.empty() ? "Input values unavailable" : "Input schema unavailable",
        Style::fontSizeBody * scale,
        colorSpecFromRole(ColorRole::OnErrorContainer), FontWeight::Bold
    ));
    notice->addChild(makeLabel(
        error, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnErrorContainer)
    ));
    page->addChild(std::move(notice));
  }

  const std::string schemaLabel = m_schemaError.empty()
      ? (m_schema.version.empty() ? std::string("Loaded") : m_schema.version
            + (m_schema.revision.empty() ? std::string{} : " · " + m_schema.revision))
      : std::string("Unavailable");
  Flex* status = addSection(*page, "Status", scale);
  addStatusRow(*status, "Schema", schemaLabel, scale, true);
  addStatusRow(
      *status, "Effective source",
      m_inputError.empty() ? "umbriel config get input --json" : m_inputError, scale, true
  );
  addStatusRow(*status, "Input leaves", std::to_string(inputLeafCount), scale);
  addStatusRow(*status, "Managed", std::to_string(managedCount), scale);
  addStatusRow(*status, "Pending reset", std::to_string(pendingCount), scale);
  addStatusRow(*status, "Not active", std::to_string(inactiveCount), scale);
  addStatusRow(*status, "Per-device overrides", std::to_string(deviceCount), scale);
  auto statusActions = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  statusActions->addChild(ui::spacer());
  statusActions->addChild(ui::button({
      .text = "Refresh",
      .fontSize = Style::fontSizeCaption * scale,
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() {
        loadSchema();
        requestRebuild();
      },
  }));
  status->addChild(std::move(statusActions));
  status->addChild(makeLabel(
      "Managed values are written sparsely to umbriel-settings.toml. Cursor theme and size are edited on the "
      "Cursors page, and [[input.device]] overrides are left alone.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  const auto matches = [&query](const schema_meta::FieldMeta& meta, const schema::Option& option) {
    if (query.empty()) {
      return true;
    }
    return StringUtils::containsInsensitive(meta.label, query)
        || StringUtils::containsInsensitive(option.path, query)
        || StringUtils::containsInsensitive(meta.description, query);
  };
  const auto formatNumber = [](double value) {
    std::string text = std::format("{:.3F}", value);
    while (!text.empty() && text.back() == '0') {
      text.pop_back();
    }
    if (!text.empty() && text.back() == '.') {
      text.pop_back();
    }
    return text;
  };


  const auto clearNotice = [this]() {
    m_applyNotice.clear();
    m_applyNoticeError = false;
  };
  const auto stageValue = [this, clearNotice](std::string_view path, const nlohmann::json& value) {
    if (!m_store.loaded()) {
      return;
    }
    if (value.is_boolean()) {
      m_store.setBool(path, value.get<bool>());
    } else if (value.is_number_integer()) {
      m_store.setInt(path, value.get<int>());
    } else if (value.is_number()) {
      m_store.setDouble(path, value.get<double>());
    } else if (value.is_string()) {
      m_store.setString(path, value.get<std::string>());
    } else if (value.is_array()) {
      if (std::ranges::all_of(value, [](const nlohmann::json& item) { return item.is_string(); })) {
        std::vector<std::string> items;
        for (const nlohmann::json& item : value) {
          items.push_back(item.get<std::string>());
        }
        m_store.setStringArray(path, items);
      } else if (std::ranges::all_of(value, [](const nlohmann::json& item) { return item.is_number(); })) {
        std::vector<double> items;
        for (const nlohmann::json& item : value) {
          items.push_back(item.get<double>());
        }
        m_store.setDoubleArray(path, items);
      }
    }
    clearNotice();
    requestRebuild();
  };

  const auto addOptionRow = [&](Flex& body, const schema::Option& option, const schema_meta::FieldMeta& meta) {
    const schema_values::Resolution resolution = resolve(option);
    const bool canReset = resolution.origin == schema_values::Origin::Managed
        || resolution.origin == schema_values::Origin::PendingReset
        || resolution.origin == schema_values::Origin::NotActive;

    auto row = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * scale,
        .paddingV = Style::spaceSm * scale,
        .fillWidth = true,
    });
    auto titleRow = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * scale,
        .fillWidth = true,
    });
    titleRow->addChild(makeLabel(
        meta.label.empty() ? option.path : meta.label, Style::fontSizeBody * scale,
        colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
    ));
    addOriginBadges(*titleRow, resolution, scale);
    titleRow->addChild(ui::spacer());
    if (canReset) {
      titleRow->addChild(ui::button({
          .text = "Reset",
          .fontSize = Style::fontSizeMini * scale,
          .variant = ButtonVariant::Ghost,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick =
              [this, clearNotice, path = option.path]() {
                (void)m_store.remove(path);
                clearNotice();
                requestRebuild();
              },
      }));
    }

    schema_form::Context context{
        .option = option,
        .value = resolution.hasValue ? &resolution.value : nullptr,
        .hasValue = resolution.hasValue,
        .managed = m_store.contains(option.path),
        .enabled = controlsEnabled,
        .scale = scale,
        .unit = meta.unit,
        .stage = [stageValue, path = option.path](const nlohmann::json& value) {
          stageValue(path, value);
        },
        .clear =
            [this, clearNotice, path = option.path]() {
              (void)m_store.remove(path);
              clearNotice();
              requestRebuild();
            },
    };
    auto control = schema_form::buildControl(context);
    const bool inlineBool = isInlineBoolOption(option);
    if (inlineBool) {
      titleRow->addChild(std::move(control));
    }
    row->addChild(std::move(titleRow));

    std::string caption = option.path + "  ·  " + std::string(schema::kindName(option.kind));
    if (option.min.has_value() && option.max.has_value()) {
      caption += "  ·  range " + formatNumber(*option.min) + ".." + formatNumber(*option.max);
    }
    if (option.hasDefault) {
      caption += "  ·  default " + option.defaultValue.dump();
    }
    if (!option.format.empty()) {
      caption += "  ·  format " + option.format;
    }
    if (!option.values.empty() && option.kind == schema::Kind::String) {
      caption += "  ·  values";
      for (const std::string& value : option.values) {
        caption += " " + value;
      }
    }
    row->addChild(makeLabel(
        caption, Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    if (!meta.description.empty()) {
      row->addChild(makeLabel(
          meta.description, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
    }

    if (!inlineBool) {
      control->setFlexGrow(1.0F);
      auto controlRow = ui::row({
          .align = FlexAlign::Center,
          .gap = Style::spaceSm * scale,
          .fillWidth = true,
      });
      controlRow->addChild(std::move(control));
      row->addChild(std::move(controlRow));
    }

    body.addChild(std::move(row));
    body.addChild(ui::separator({}));
  };

  const auto storeNumber = [this](std::string_view path) -> std::optional<double> {
    const toml::node* node = m_store.get(path);
    if (node == nullptr) {
      return std::nullopt;
    }
    const nlohmann::json value = schema_values::tomlToJson(*node);
    return value.is_number() ? std::optional<double>(value.get<double>()) : std::nullopt;
  };
  const auto effectiveNumber = [this](std::string_view path) -> std::optional<double> {
    const auto found = m_inputSnapshot.values.find(std::string(path));
    if (found != m_inputSnapshot.values.end() && found->second.is_number()) {
      return found->second.get<double>();
    }
    return std::nullopt;
  };

  const auto addScrollFactorRow = [&](Flex& body, const schema::Option& option) {
    const schema_meta::FieldMeta meta = schema_meta::fieldMeta(option.path);
    const toml::node* parentNode = m_store.get(kInputScrollFactor);
    const bool parentStored = parentNode != nullptr;
    const bool parentIsTable = parentStored && parentNode->is_table();
    const bool childStored = m_store.contains(kInputScrollHorizontal) || m_store.contains(kInputScrollVertical);
    const bool managedAny = parentStored || childStored;

    int mode = 0;
    if (parentIsTable) {
      mode = 2;
    } else if (parentStored) {
      mode = 1;
    } else if (effectiveNumber(kInputScrollFactor).has_value()) {
      mode = 1;
    } else if (effectiveNumber(kInputScrollHorizontal).has_value() || effectiveNumber(kInputScrollVertical).has_value()) {
      mode = 2;
    }

    const double uniformBase = effectiveNumber(kInputScrollFactor).value_or(1.0);
    const double uniformValue = storeNumber(kInputScrollFactor).value_or(uniformBase);
    const double horizontalValue =
        storeNumber(kInputScrollHorizontal).value_or(effectiveNumber(kInputScrollHorizontal).value_or(uniformValue));
    const double verticalValue =
        storeNumber(kInputScrollVertical).value_or(effectiveNumber(kInputScrollVertical).value_or(uniformValue));

    schema_values::Resolution resolution = resolve(option);
    if (resolution.origin != schema_values::Origin::NotActive) {
      if (managedAny) {
        resolution.origin = schema_values::Origin::Managed;
      } else if (m_inputBaseline.contains(std::string(kInputScrollFactor))
                 || m_inputBaseline.contains(std::string(kInputScrollHorizontal))
                 || m_inputBaseline.contains(std::string(kInputScrollVertical))) {
        resolution.origin = schema_values::Origin::PendingReset;
      } else if (mode != 0) {
        resolution.origin = schema_values::Origin::Inherited;
      } else {
        resolution.origin = schema_values::Origin::Default;
      }
    }

    auto saveNotice = [this]() {
      m_applyNotice.clear();
      m_applyNoticeError = false;
    };
    const auto stageUniform = [this, saveNotice](double value) {
      (void)m_store.remove(kInputScrollHorizontal);
      (void)m_store.remove(kInputScrollVertical);
      m_store.setDouble(kInputScrollFactor, value);
      saveNotice();
      requestRebuild();
    };
    const auto stagePerAxis = [this, saveNotice](double horizontal, double vertical) {
      toml::table table;
      table.insert("horizontal", horizontal);
      table.insert("vertical", vertical);
      m_store.setTable(kInputScrollFactor, std::move(table));
      saveNotice();
      requestRebuild();
    };

    auto row = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * scale,
        .paddingV = Style::spaceSm * scale,
        .fillWidth = true,
    });
    auto titleRow = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * scale,
        .fillWidth = true,
    });
    titleRow->addChild(makeLabel(
        meta.label, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
    ));
    addOriginBadges(*titleRow, resolution, scale);
    titleRow->addChild(ui::spacer());
    if (managedAny) {
      titleRow->addChild(ui::button({
          .text = "Reset",
          .fontSize = Style::fontSizeMini * scale,
          .variant = ButtonVariant::Ghost,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick = [this, saveNotice]() {
            (void)m_store.remove(kInputScrollFactor);
            (void)m_store.remove(kInputScrollHorizontal);
            (void)m_store.remove(kInputScrollVertical);
            saveNotice();
            requestRebuild();
          },
      }));
    }
    row->addChild(std::move(titleRow));

    std::string caption =
        option.path + "  ·  " + std::string(schema::kindName(option.kind)) + "  ·  range "
        + formatNumber(option.min.value_or(0.0)) + ".." + formatNumber(option.max.value_or(0.0));
    row->addChild(makeLabel(
        caption, Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    row->addChild(makeLabel(
        meta.description, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));

    std::vector<ui::SegmentedOption> modes;
    modes.push_back({.label = "Default"});
    modes.push_back({.label = "Uniform"});
    modes.push_back({.label = "Per-axis"});
    row->addChild(ui::segmented({
        .options = std::move(modes),
        .selectedIndex = static_cast<std::size_t>(mode),
        .fontSize = Style::fontSizeCaption * scale,
        .scale = scale,
        .compact = true,
        .enabled = controlsEnabled,
        .width = 320.0F * scale,
        .onChange =
            [this, saveNotice, managedAny, mode, stageUniform, stagePerAxis, uniformValue,
             horizontalValue, verticalValue](std::size_t index) {
              if (index == 0) {
                if (!managedAny) {
                  return;
                }
                (void)m_store.remove(kInputScrollFactor);
                (void)m_store.remove(kInputScrollHorizontal);
                (void)m_store.remove(kInputScrollVertical);
                saveNotice();
                requestRebuild();
                return;
              }
              if (index == 1) {
                if (mode != 1 || !managedAny) {
                  stageUniform(uniformValue);
                }
                return;
              }
              if (mode != 2 || !managedAny) {
                stagePerAxis(horizontalValue, verticalValue);
              }
            },
    }));

    const auto addSlider = [&](double value, std::function<void(double)> onChanged,
                               std::function<void(double)> onDragEnd) {
      auto valueLabel = ui::label({
          .text = formatNumber(value),
          .fontSize = Style::fontSizeMini * scale,
          .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
      });
      Label* valueLabelPtr = valueLabel.get();
      auto slider = ui::slider({
          .minValue = option.min.value_or(0.1),
          .maxValue = option.max.value_or(10.0),
          .step = 0.1,
          .value = value,
          .enabled = controlsEnabled,
          .flexGrow = 1.0F,
          .onValueChanged =
              [valueLabelPtr, onChanged](double next) {
                std::string text = std::format("{:.3F}", next);
                while (!text.empty() && text.back() == '0') {
                  text.pop_back();
                }
                if (!text.empty() && text.back() == '.') {
                  text.pop_back();
                }
                valueLabelPtr->setText(text);
                onChanged(next);
              },
      });
      Slider* sliderPtr = slider.get();
      sliderPtr->setOnDragEnd([sliderPtr, value, onDragEnd]() {
        if (std::abs(sliderPtr->value() - value) > 1e-9) {
          onDragEnd(sliderPtr->value());
        }
      });
      auto column = ui::column({
          .align = FlexAlign::Stretch,
          .gap = Style::spaceXs * scale,
          .fillWidth = true,
      });
      column->addChild(std::move(slider));
      column->addChild(std::move(valueLabel));
      return column;
    };
    auto values = std::make_shared<std::pair<double, double>>(horizontalValue, verticalValue);
    if (mode == 1) {
      row->addChild(addSlider(
          uniformValue,
          [](double) {},
          [stageUniform](double value) { stageUniform(value); }
      ));
    } else if (mode == 2) {
      row->addChild(addSlider(
          horizontalValue,
          [values](double value) { values->first = value; },
          [values, stagePerAxis](double value) {
            values->first = value;
            stagePerAxis(values->first, values->second);
          }
      ));
      row->addChild(addSlider(
          verticalValue,
          [values](double value) { values->second = value; },
          [values, stagePerAxis](double value) {
            values->second = value;
            stagePerAxis(values->first, values->second);
          }
      ));
    }

    body.addChild(std::move(row));
    body.addChild(ui::separator({}));
  };

  std::size_t visibleRows = 0;
  for (const schema_meta::Section& section : schema_meta::inputSections()) {
    Flex* body = nullptr;
    for (const std::string& path : section.paths) {
      const schema::Option* option = m_schema.find(path);
      if (option == nullptr) {
        continue;
      }
      const schema_meta::FieldMeta meta = schema_meta::fieldMeta(path);
      if (!matches(meta, *option)) {
        continue;
      }
      if (body == nullptr) {
        body = addPageSection(*page, pillRow, section.title, section.id, expanded, scale, !searching);
      }
      if (path == kInputScrollFactor) {
        addScrollFactorRow(*body, *option);
      } else {
        addOptionRow(*body, *option, meta);
      }
      ++visibleRows;
    }
  }

  {
    Flex* additional = nullptr;
    for (const schema::Option* option : additionalLeaves) {
      const schema_meta::FieldMeta meta = schema_meta::autoMeta(option->path);
      if (!matches(meta, *option)) {
        continue;
      }
      if (additional == nullptr) {
        additional = addPageSection(*page, pillRow, "Additional", "additional", expanded, scale, !searching);
      }
      addOptionRow(*additional, *option, meta);
      ++visibleRows;
    }
  }
  hideEmptyPillRow(pillRow);

  if (visibleRows == 0 && m_schemaError.empty()) {
    Flex* empty = addSection(*page, "No input settings", scale);
    empty->addChild(makeLabel(
        query.empty() ? "No Input settings were found in the Umbriel schema."
                      : "No Input settings match \"" + query + "\".",
        Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
  }

  Flex* integration = addSection(*page, "Apply", scale);
  addStatusRow(*integration, "Unapplied edits", hasPendingChanges() ? "Yes" : "No", scale);
  integration->addChild(makeLabel(
      "Reset Page removes input.* leaves from the managed file but keeps input.cursor.theme, input.cursor.size, "
      "and per-device [[input.device]] rules.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  auto actions = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  actions->addChild(ui::button({
      .text = "Reset Page",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = !m_schema.options.empty() && m_store.loaded(),
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { resetInputPage(); },
  }));
  actions->addChild(ui::spacer());
  actions->addChild(ui::button({
      .text = "Discard",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges(),
      .variant = ButtonVariant::Ghost,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { discardChanges(); },
  }));
  actions->addChild(ui::button({
      .text = "Apply",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges() && m_store.loaded(),
      .variant = ButtonVariant::Primary,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceMd * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { applyChanges(); },
  }));
  integration->addChild(std::move(actions));

  (void)renderer;
  return page;
}

std::unique_ptr<Node> SettingsWindow::buildLayoutPage(Renderer& renderer, float scale) {
  auto page = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceMd * scale,
  });

  addGeneralNotice(*page, scale);

  page->addChild(buildPageHero(
      "layout", "Layout & Workspaces",
      "Global layout, scrolling, master, tabs, struts, and overview settings come from Umbriel's runtime "
      "schema. Workspace inventory is managed on Displays; workspace rules are managed below. Colors are "
      "never edited here.",
      scale
  ));

  const bool controlsEnabled = m_schemaError.empty() && m_layoutError.empty() && m_outputError.empty()
      && m_store.loaded();
  const auto storeValueFor = [this](std::string_view path) -> std::optional<nlohmann::json> {
    if (const toml::node* node = m_store.get(path); node != nullptr) {
      nlohmann::json value = schema_values::tomlToJson(*node);
      if (!value.is_null()) {
        return value;
      }
    }
    return std::nullopt;
  };
  const auto resolveLayout = [&](const schema::Option& option) {
    const auto baseline = m_layoutBaseline.find(option.path);
    return schema_values::resolveOrigin(
        option, storeValueFor(option.path),
        baseline == m_layoutBaseline.end() ? std::nullopt
                                           : std::optional<nlohmann::json>(baseline->second),
        m_layoutSnapshot.values
    );
  };
  const auto resolveOutput = [&](const schema::Option& option) {
    const auto baseline = m_outputBaseline.find(option.path);
    return schema_values::resolveOrigin(
        option, storeValueFor(option.path),
        baseline == m_outputBaseline.end() ? std::nullopt
                                           : std::optional<nlohmann::json>(baseline->second),
        m_outputSnapshot.values
    );
  };

  std::vector<const schema::Option*> layoutLeaves;
  for (const std::string_view prefix : {"layout", "workspaces", "overview"}) {
    const std::vector<const schema::Option*> leaves = m_schema.leaves(prefix);
    layoutLeaves.insert(layoutLeaves.end(), leaves.begin(), leaves.end());
  }

  const std::string query = m_searchQuery;
  const bool searching = !query.empty();
  std::set<std::string> curated;
  for (const schema_meta::Section& section : schema_meta::layoutSections()) {
    for (const std::string& path : section.paths) {
      curated.insert(path);
    }
  }
  std::vector<const schema::Option*> additionalLeaves;
  for (const schema::Option* option : layoutLeaves) {
    if (!curated.contains(option->path)) {
      additionalLeaves.push_back(option);
    }
  }

  std::unordered_set<std::string>& expanded = m_pageExpandedSections[Page::Layout];
  Flex* pillRow = nullptr;
  if (!searching) {
    pillRow = addPillRow(*page, scale);
  }

  std::size_t managedCount = 0;
  std::size_t pendingCount = 0;
  std::size_t inactiveCount = 0;
  for (const schema::Option* option : layoutLeaves) {
    if (m_store.contains(option->path)) {
      ++managedCount;
    }
    switch (resolveLayout(*option).origin) {
    case schema_values::Origin::PendingReset:
      ++pendingCount;
      break;
    case schema_values::Origin::NotActive:
      ++inactiveCount;
      break;
    default:
      break;
    }
  }

  if (!m_schemaError.empty() || !m_layoutError.empty() || !m_outputError.empty()) {
    std::string error = !m_schemaError.empty() ? m_schemaError : m_layoutError;
    if (error.empty()) {
      error = m_outputError;
    } else if (!m_outputError.empty()) {
      error += '\n';
      error += m_outputError;
    }
    auto notice = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * scale,
        .padding = Style::spaceMd * scale,
        .fill = colorSpecFromRole(ColorRole::ErrorContainer, 0.55F),
        .radius = Style::scaledRadiusMd(scale),
        .border = colorSpecFromRole(ColorRole::Error, 0.55F),
        .borderWidth = Style::borderWidth,
    });
    notice->addChild(makeLabel(
        !m_schemaError.empty() ? "Layout schema unavailable"
            : (!m_layoutError.empty() && !m_outputError.empty()) ? "Layout values unavailable"
                                                                  : "Part of Layout is unavailable",
        Style::fontSizeBody * scale,
        colorSpecFromRole(ColorRole::OnErrorContainer), FontWeight::Bold
    ));
    notice->addChild(makeLabel(
        error, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnErrorContainer)
    ));
    page->addChild(std::move(notice));
  }

  const std::string schemaLabel = m_schemaError.empty()
      ? (m_schema.version.empty() ? std::string("Loaded") : m_schema.version
            + (m_schema.revision.empty() ? std::string{} : " · " + m_schema.revision))
      : std::string("Unavailable");
  Flex* status = addSection(*page, "Status", scale);
  addStatusRow(*status, "Schema", schemaLabel, scale, true);
  addStatusRow(
      *status, "Effective source",
      m_layoutError.empty() && m_outputError.empty()
          ? "umbriel config get layout/workspaces/overview/output --json"
          : (m_layoutError.empty() ? m_outputError : m_layoutError),
      scale, true
  );
  addStatusRow(*status, "Layout leaves", std::to_string(layoutLeaves.size()), scale);
  addStatusRow(*status, "Managed", std::to_string(managedCount), scale);
  addStatusRow(*status, "Pending reset", std::to_string(pendingCount), scale);
  addStatusRow(*status, "Not active", std::to_string(inactiveCount), scale);
  addStatusRow(*status, "Outputs", std::to_string(m_state.outputs.size()), scale);
  addStatusRow(*status, "Runtime workspaces", std::to_string(m_workspaces.workspaces.size()), scale);
  auto statusActions = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  statusActions->addChild(ui::spacer());
  statusActions->addChild(ui::button({
      .text = "Refresh",
      .fontSize = Style::fontSizeCaption * scale,
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() {
        loadSchema();
        refreshWorkspaces();
        refreshWorkspaceRules();
        requestRebuild();
      },
  }));
  status->addChild(std::move(statusActions));
  status->addChild(makeLabel(
      "Workspace inventory is managed on Displays. Per-output layout overrides are sparse; runtime "
      "workspace rows are read-only.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  if (!searching) {
  Flex* runtime = addPageSection(
      *page, pillRow, "Runtime workspaces", "runtime-workspaces", expanded, scale, true
  );
  if (!m_workspacesError.empty()) {
    runtime->addChild(makeLabel(
        m_workspacesError, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Error)
    ));
  } else if (m_workspaces.workspaces.empty()) {
    runtime->addChild(makeLabel(
        "No runtime workspaces were reported.", Style::fontSizeBody * scale,
        colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
  } else {
    struct WorkspaceGroup {
      std::string output;
      std::vector<const workspaces::Workspace*> items;
    };
    std::vector<WorkspaceGroup> groups;
    for (const workspaces::Workspace& workspace : m_workspaces.workspaces) {
      auto group = std::ranges::find_if(groups, [&workspace](const WorkspaceGroup& candidate) {
        return candidate.output == workspace.output;
      });
      if (group == groups.end()) {
        groups.push_back({.output = workspace.output, .items = {}});
        group = groups.end() - 1;
      }
      group->items.push_back(&workspace);
    }

    for (const WorkspaceGroup& group : groups) {
      auto outputRow = ui::row({
          .align = FlexAlign::Center,
          .gap = Style::spaceSm * scale,
          .fillWidth = true,
      });
      outputRow->addChild(makeLabel(
          group.output.empty() ? "Unassigned" : group.output, Style::fontSizeBody * scale,
          colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
      ));
      outputRow->addChild(makeBadge(
          std::format("{} workspace{}", group.items.size(), group.items.size() == 1 ? "" : "s"),
          colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.55F),
          colorSpecFromRole(ColorRole::OnSurfaceVariant), scale
      ));
      runtime->addChild(std::move(outputRow));

      for (const workspaces::Workspace* workspace : group.items) {
        auto row = ui::row({
            .align = FlexAlign::Center,
            .wrap = true,
            .gap = Style::spaceXs * scale,
            .paddingV = Style::spaceXs * scale,
            .fillWidth = true,
        });
        std::string title = std::format("#{}", workspace->index);
        if (workspace->named && !workspace->name.empty()) {
          title += " · " + workspace->name;
        }
        auto titleLabel = makeLabel(
            title, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurface)
        );
        titleLabel->setMinWidth(92.0F * scale);
        row->addChild(std::move(titleLabel));
        if (workspace->active) {
          row->addChild(makeBadge(
              "Active", colorSpecFromRole(ColorRole::Primary, 0.16F),
              colorSpecFromRole(ColorRole::Primary), scale
          ));
        }
        if (workspace->focused) {
          row->addChild(makeBadge(
              "Focused", colorSpecFromRole(ColorRole::Secondary, 0.16F),
              colorSpecFromRole(ColorRole::Secondary), scale
          ));
        }
        if (workspace->layoutOverride) {
          row->addChild(makeBadge(
              "Override", colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.65F),
              colorSpecFromRole(ColorRole::OnSurfaceVariant), scale
          ));
        }
        row->addChild(ui::spacer());
        row->addChild(makeLabel(
            workspace->layout.empty() ? "global layout" : workspace->layout,
            Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
        ));
        row->addChild(makeLabel(
            workspace->occupied
                ? std::format("{} window{}", workspace->windowCount, workspace->windowCount == 1 ? "" : "s")
                : std::string("empty"),
            Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
        ));
        runtime->addChild(std::move(row));
      }
      runtime->addChild(ui::separator({}));
    }
  }
  auto runtimeActions = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  runtimeActions->addChild(ui::spacer());
  runtimeActions->addChild(ui::button({
      .text = "Open Displays",
      .fontSize = Style::fontSizeCaption * scale,
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { selectPage(Page::Displays, true); },
  }));
  runtime->addChild(std::move(runtimeActions));
  runtime->addChild(makeLabel(
      "This runtime list is read-only. Workspace rules are edited in the section below.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  }

  const auto matches = [&query](const schema_meta::FieldMeta& meta, const schema::Option& option) {
    if (query.empty()) {
      return true;
    }
    return StringUtils::containsInsensitive(meta.label, query)
        || StringUtils::containsInsensitive(option.path, query)
        || StringUtils::containsInsensitive(meta.description, query);
  };
  const auto formatNumber = [](double value) {
    std::string text = std::format("{:.3F}", value);
    while (!text.empty() && text.back() == '0') {
      text.pop_back();
    }
    if (!text.empty() && text.back() == '.') {
      text.pop_back();
    }
    return text;
  };


  const auto clearNotice = [this]() {
    m_applyNotice.clear();
    m_applyNoticeError = false;
  };
  const auto stageValue = [this, clearNotice](std::string_view path, const nlohmann::json& value) {
    if (!m_store.loaded()) {
      return;
    }
    if (value.is_boolean()) {
      m_store.setBool(path, value.get<bool>());
    } else if (value.is_number_integer()) {
      m_store.setInt(path, value.get<int>());
    } else if (value.is_number()) {
      m_store.setDouble(path, value.get<double>());
    } else if (value.is_string()) {
      m_store.setString(path, value.get<std::string>());
    } else if (value.is_array()) {
      if (std::ranges::all_of(value, [](const nlohmann::json& item) { return item.is_string(); })) {
        std::vector<std::string> items;
        for (const nlohmann::json& item : value) {
          items.push_back(item.get<std::string>());
        }
        m_store.setStringArray(path, items);
      } else if (std::ranges::all_of(value, [](const nlohmann::json& item) { return item.is_number(); })) {
        std::vector<double> items;
        for (const nlohmann::json& item : value) {
          items.push_back(item.get<double>());
        }
        m_store.setDoubleArray(path, items);
      }
    }
    clearNotice();
    requestRebuild();
  };

  const auto addRow = [&](Flex& body, const schema::Option& option, const schema_meta::FieldMeta& meta,
                          const schema_values::Resolution& resolution, std::string_view defaultLabel) {
    const bool canReset = resolution.origin == schema_values::Origin::Managed
        || resolution.origin == schema_values::Origin::PendingReset
        || resolution.origin == schema_values::Origin::NotActive;

    auto row = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * scale,
        .paddingV = Style::spaceSm * scale,
        .fillWidth = true,
    });
    auto titleRow = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * scale,
        .fillWidth = true,
    });
    titleRow->addChild(makeLabel(
        meta.label.empty() ? option.path : meta.label, Style::fontSizeBody * scale,
        colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
    ));
    addOriginBadges(*titleRow, resolution, scale);
    titleRow->addChild(ui::spacer());
    if (canReset) {
      titleRow->addChild(ui::button({
          .text = "Reset",
          .fontSize = Style::fontSizeMini * scale,
          .variant = ButtonVariant::Ghost,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick =
              [this, clearNotice, path = option.path]() {
                (void)m_store.remove(path);
                clearNotice();
                requestRebuild();
              },
      }));
    }

    schema_form::Context context{
        .option = option,
        .value = resolution.hasValue ? &resolution.value : nullptr,
        .hasValue = resolution.hasValue,
        .managed = m_store.contains(option.path),
        .enabled = controlsEnabled,
        .scale = scale,
        .unit = meta.unit,
        .defaultLabel = std::string(defaultLabel),
        .stage = [stageValue, path = option.path](const nlohmann::json& value) {
          stageValue(path, value);
        },
        .clear =
            [this, clearNotice, path = option.path]() {
              (void)m_store.remove(path);
              clearNotice();
              requestRebuild();
            },
    };
    auto control = schema_form::buildControl(context);
    const bool inlineBool = isInlineBoolOption(option);
    if (inlineBool) {
      titleRow->addChild(std::move(control));
    }
    row->addChild(std::move(titleRow));

    std::string caption = option.path + "  ·  " + std::string(schema::kindName(option.kind));
    if (option.min.has_value() && option.max.has_value()) {
      caption += "  ·  range " + formatNumber(*option.min) + ".." + formatNumber(*option.max);
    }
    if (option.hasDefault) {
      caption += "  ·  default " + option.defaultValue.dump();
    }
    if (!option.format.empty()) {
      caption += "  ·  format " + option.format;
    }
    if (!option.values.empty()
        && (option.kind == schema::Kind::String || option.kind == schema::Kind::EnumOrArray)) {
      caption += "  ·  values";
      for (const std::string& value : option.values) {
        caption += " " + value;
      }
    }
    row->addChild(makeLabel(
        caption, Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    if (!meta.description.empty()) {
      row->addChild(makeLabel(
          meta.description, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
    }

    if (!inlineBool) {
      control->setFlexGrow(1.0F);
      auto controlRow = ui::row({
          .align = FlexAlign::Center,
          .gap = Style::spaceSm * scale,
          .fillWidth = true,
      });
      controlRow->addChild(std::move(control));
      row->addChild(std::move(controlRow));
    }

    body.addChild(std::move(row));
    body.addChild(ui::separator({}));
  };

  std::size_t visibleRows = 0;

  for (const schema_meta::Section& section : schema_meta::layoutSections()) {
    Flex* body = nullptr;
    for (const std::string& path : section.paths) {
      const schema::Option* option = m_schema.find(path);
      if (option == nullptr) {
        continue;
      }
      const schema_meta::FieldMeta meta = schema_meta::fieldMeta(path);
      if (!matches(meta, *option)) {
        continue;
      }
      if (body == nullptr) {
        body = addPageSection(*page, pillRow, section.title, section.id, expanded, scale, !searching);
      }
      addRow(*body, *option, meta, resolveLayout(*option), "Default");
      ++visibleRows;
    }
  }

  const auto ruleOutputLabel = [](const nlohmann::json& rule) {
    const nlohmann::json* output = jsonField(rule, "output");
    if (output != nullptr && output->is_string()) {
      const std::string value = output->get<std::string>();
      if (!value.empty() && value != "*") {
        return value;
      }
    }
    return std::string("All outputs");
  };
  const auto ruleSelectorLabel = [&](const nlohmann::json& rule) {
    std::string selector;
    const nlohmann::json* index = jsonField(rule, "index");
    if (index != nullptr && index->is_number_integer()) {
      selector = "Index " + std::to_string(index->get<std::int64_t>());
    } else {
      const nlohmann::json* name = jsonField(rule, "name");
      if (name != nullptr && name->is_string() && !name->get<std::string>().empty()) {
        selector = "Name \"" + name->get<std::string>() + "\"";
      } else {
        selector = "No selector";
      }
    }
    return selector + " · " + ruleOutputLabel(rule);
  };
  const auto ruleLayoutSummary = [&](const nlohmann::json& rule) {
    std::vector<std::string> parts;
    const nlohmann::json* layout = jsonField(rule, "layout");
    if (layout != nullptr && layout->is_object()) {
      if (const nlohmann::json* mode = jsonField(*layout, "mode");
          mode != nullptr && mode->is_string()) {
        parts.push_back("mode " + mode->get<std::string>());
      }
      if (const nlohmann::json* gap = jsonField(*layout, "gap");
          gap != nullptr && gap->is_number_integer()) {
        parts.push_back("gap " + std::to_string(gap->get<int>()) + " px");
      }
      const nlohmann::json* struts = jsonField(*layout, "struts");
      if (struts != nullptr && struts->is_object()) {
        std::string summary = "struts";
        const auto appendStrut = [&](std::string_view key, std::string_view label) {
          const nlohmann::json* value = jsonField(*struts, key);
          if (value != nullptr && value->is_number_integer()) {
            summary += " ";
            summary += label;
            summary += std::to_string(value->get<int>());
          }
        };
        appendStrut("left", "L");
        appendStrut("right", "R");
        appendStrut("top", "T");
        appendStrut("bottom", "B");
        if (summary != "struts") {
          parts.push_back(summary);
        }
      }
    }
    if (parts.empty()) {
      return std::string("No layout overrides");
    }
    std::string summary;
    for (const std::string& part : parts) {
      if (!summary.empty()) {
        summary += "  ·  ";
      }
      summary += part;
    }
    return summary;
  };

  {
  Flex* rulesSection = addPageSection(
      *page, pillRow, "Workspace rules", "workspace-rules", expanded, scale, !searching
  );
  std::size_t inheritedRuleCount = 0;
  for (const nlohmann::json& rule : m_workspaceRules.effective) {
    if (!workspace_rules::isManaged(m_workspaceRules, rule)
        && !workspace_rules::isSavedManaged(m_workspaceRules, rule)) {
      ++inheritedRuleCount;
    }
  }
  addStatusRow(*rulesSection, "Managed rules", std::to_string(m_workspaceRules.managed.size()), scale);
  addStatusRow(*rulesSection, "Inherited rules", std::to_string(inheritedRuleCount), scale);
  if (!m_workspaceRulesError.empty()) {
    rulesSection->addChild(makeLabel(
        m_workspaceRulesError, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Error)
    ));
  }
  rulesSection->addChild(makeLabel(
      "Managed rules are written as [[workspace]] entries. Inherited rules stay in the file that owns "
      "them and are read-only here; duplicate selectors are rejected.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  const auto ruleMatchesSearch = [&](const nlohmann::json& rule) {
    if (query.empty()) {
      return true;
    }
    return StringUtils::containsInsensitive(ruleSelectorLabel(rule), query)
        || StringUtils::containsInsensitive(ruleLayoutSummary(rule), query);
  };

  std::size_t visibleRuleCards = 0;
  const auto addRuleCard = [&](const nlohmann::json& rule, bool managed) {
    if (!ruleMatchesSearch(rule)) {
      return;
    }
    const std::string key = workspace_rules::selectorKey(rule);
    auto card = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * scale,
        .paddingV = Style::spaceSm * scale,
        .fillWidth = true,
    });
    auto titleRow = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * scale,
        .fillWidth = true,
    });
    titleRow->addChild(makeLabel(
        ruleSelectorLabel(rule), Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurface),
        FontWeight::Bold
    ));
    titleRow->addChild(makeBadge(
        managed ? "Managed" : "Inherited",
        managed ? colorSpecFromRole(ColorRole::Primary, 0.16F)
                : colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.65F),
        managed ? colorSpecFromRole(ColorRole::Primary) : colorSpecFromRole(ColorRole::OnSurfaceVariant),
        scale
    ));
    titleRow->addChild(ui::spacer());
    if (managed && !key.empty()) {
      titleRow->addChild(ui::button({
          .text = "Edit",
          .fontSize = Style::fontSizeMini * scale,
          .variant = ButtonVariant::Ghost,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick =
              [this, rule, key]() {
                m_workspaceRuleDraft = rule;
                m_workspaceRuleEditKey = key;
                m_workspaceRuleError.clear();
                requestRebuild();
              },
      }));
      titleRow->addChild(ui::button({
          .text = "Delete",
          .fontSize = Style::fontSizeMini * scale,
          .variant = ButtonVariant::Ghost,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick =
              [this, key]() {
                std::vector<nlohmann::json> updated;
                for (const nlohmann::json& existing : m_workspaceRules.managed) {
                  if (workspace_rules::selectorKey(existing) != key) {
                    updated.push_back(existing);
                  }
                }
                workspace_rules::setManagedRules(m_store, updated);
                m_workspaceRules.managed = std::move(updated);
                if (m_workspaceRuleEditKey == key) {
                  m_workspaceRuleDraft.reset();
                  m_workspaceRuleEditKey.clear();
                }
                m_workspaceRuleError.clear();
                m_applyNotice.clear();
                m_applyNoticeError = false;
                requestRebuild();
              },
      }));
    }
    card->addChild(std::move(titleRow));
    card->addChild(makeLabel(
        ruleLayoutSummary(rule), Style::fontSizeCaption * scale,
        colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    if (!managed) {
      card->addChild(makeLabel(
          "Edit this rule in the file that owns it.", Style::fontSizeMini * scale,
          colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
    }
    rulesSection->addChild(std::move(card));
    rulesSection->addChild(ui::separator({}));
    ++visibleRuleCards;
    ++visibleRows;
  };

  for (const nlohmann::json& rule : m_workspaceRules.effective) {
    if (!workspace_rules::isManaged(m_workspaceRules, rule)
        && !workspace_rules::isSavedManaged(m_workspaceRules, rule)) {
      addRuleCard(rule, false);
    }
  }
  for (const nlohmann::json& rule : m_workspaceRules.managed) {
    addRuleCard(rule, true);
  }
  if (visibleRuleCards == 0) {
    rulesSection->addChild(makeLabel(
        query.empty() ? "No workspace rules are defined."
                      : "No workspace rules match \"" + query + "\".",
        Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
  }

  auto ruleActions = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  ruleActions->addChild(ui::button({
      .text = "Add Rule",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = !m_schema.options.empty() && m_store.loaded(),
      .variant = ButtonVariant::Primary,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick =
          [this]() {
            nlohmann::json draft = nlohmann::json::object();
            draft["index"] = 1;
            m_workspaceRuleDraft = std::move(draft);
            m_workspaceRuleEditKey.clear();
            m_workspaceRuleError.clear();
            requestRebuild();
          },
  }));
  ruleActions->addChild(ui::spacer());
  if (m_workspaceRuleDraft.has_value()) {
    ruleActions->addChild(makeLabel(
        m_workspaceRuleEditKey.empty() ? "Adding a rule" : "Editing a rule",
        Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
  }
  rulesSection->addChild(std::move(ruleActions));

  if (m_workspaceRuleDraft.has_value()) {
    nlohmann::json& draft = *m_workspaceRuleDraft;
    const nlohmann::json* draftIndex = jsonField(draft, "index");
    const bool indexMode = draftIndex != nullptr && draftIndex->is_number_integer();
    auto form = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceSm * scale,
        .padding = Style::spaceSm * scale,
        .fill = colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.35F),
        .radius = Style::scaledRadiusMd(scale),
        .border = colorSpecFromRole(ColorRole::OutlineVariant, 0.55F),
        .borderWidth = Style::borderWidth,
    });
    form->addChild(makeLabel(
        m_workspaceRuleEditKey.empty() ? "New workspace rule" : "Edit workspace rule",
        Style::fontSizeTitle * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
    ));

    std::vector<ui::SegmentedOption> selectorModes;
    selectorModes.push_back({.label = "Index"});
    selectorModes.push_back({.label = "Name"});
    form->addChild(ui::segmented({
        .options = std::move(selectorModes),
        .selectedIndex = indexMode ? 0U : 1U,
        .fontSize = Style::fontSizeCaption * scale,
        .scale = scale,
        .compact = true,
        .width = 220.0F * scale,
        .onChange =
            [this](std::size_t index) {
              if (!m_workspaceRuleDraft.has_value()) {
                return;
              }
              nlohmann::json& current = *m_workspaceRuleDraft;
              if (index == 0) {
                int value = 1;
                if (const nlohmann::json* old = jsonField(current, "index");
                    old != nullptr && old->is_number_integer()) {
                  value = old->get<int>();
                }
                current.erase("name");
                current["index"] = value;
              } else {
                std::string name;
                if (const nlohmann::json* old = jsonField(current, "name");
                    old != nullptr && old->is_string()) {
                  name = old->get<std::string>();
                }
                current.erase("index");
                current["name"] = std::move(name);
              }
              m_workspaceRuleError.clear();
              requestRebuild();
            },
    }));

    auto selectorRow = ui::row({
        .align = FlexAlign::Center,
        .gap = Style::spaceSm * scale,
        .fillWidth = true,
    });
    Input* ruleNameInput = nullptr;
    Input* ruleOutputInput = nullptr;
    if (indexMode) {
      selectorRow->addChild(ui::stepper({
          .minValue = 1,
          .maxValue = 64,
          .step = 1,
          .value = static_cast<int>(std::clamp<std::int64_t>(
              jsonField(draft, "index")->get<std::int64_t>(), 1, 64
          )),
          .scale = scale,
          .width = 170.0F * scale,
          .onValueCommitted =
              [this](int value) {
                if (!m_workspaceRuleDraft.has_value()) {
                  return;
                }
                m_workspaceRuleDraft->erase("name");
                (*m_workspaceRuleDraft)["index"] = value;
                m_workspaceRuleError.clear();
                requestRebuild();
              },
      }));
    } else {
      std::string name;
      if (const nlohmann::json* current = jsonField(draft, "name");
          current != nullptr && current->is_string()) {
        name = current->get<std::string>();
      }
      selectorRow->addChild(ui::input({
          .out = &ruleNameInput,
          .value = name,
          .placeholder = std::string("Workspace name"),
          .fontSize = Style::fontSizeBody * scale,
          .controlHeight = Style::controlHeight * scale,
          .horizontalPadding = Style::spaceSm * scale,
          .clearButtonEnabled = true,
          .height = Style::controlHeight * scale,
          .flexGrow = 1.0F,
          .onSubmit =
              [this](const std::string& value) {
                if (!m_workspaceRuleDraft.has_value()) {
                  return;
                }
                const std::string trimmed = StringUtils::trim(value);
                m_workspaceRuleDraft->erase("index");
                if (trimmed.empty()) {
                  m_workspaceRuleDraft->erase("name");
                } else {
                  (*m_workspaceRuleDraft)["name"] = trimmed;
                }
                m_workspaceRuleError.clear();
                requestRebuild();
              },
          .submitOnFocusLoss = false,
      }));
    }
    std::string output;
    if (const nlohmann::json* current = jsonField(draft, "output");
        current != nullptr && current->is_string()) {
      output = current->get<std::string>();
    }
    selectorRow->addChild(ui::input({
        .out = &ruleOutputInput,
        .value = output,
        .placeholder = std::string("All outputs"),
        .fontSize = Style::fontSizeBody * scale,
        .controlHeight = Style::controlHeight * scale,
        .horizontalPadding = Style::spaceSm * scale,
        .clearButtonEnabled = true,
        .width = 180.0F * scale,
        .height = Style::controlHeight * scale,
        .onSubmit =
            [this](const std::string& value) {
              if (!m_workspaceRuleDraft.has_value()) {
                return;
              }
              const std::string trimmed = StringUtils::trim(value);
              if (trimmed.empty()) {
                m_workspaceRuleDraft->erase("output");
              } else {
                (*m_workspaceRuleDraft)["output"] = trimmed;
              }
              m_workspaceRuleError.clear();
              requestRebuild();
            },
        .submitOnFocusLoss = false,
    }));
    form->addChild(std::move(selectorRow));

    struct RuleFieldSpec {
      std::string_view path;
      std::string_view key;
    };
    static constexpr std::array<RuleFieldSpec, 11> kRuleFields{{
        {.path = "workspace[].layout.mode", .key = "layout.mode"},
        {.path = "workspace[].layout.gap", .key = "layout.gap"},
        {.path = "workspace[].layout.struts.left", .key = "layout.struts.left"},
        {.path = "workspace[].layout.struts.right", .key = "layout.struts.right"},
        {.path = "workspace[].layout.struts.top", .key = "layout.struts.top"},
        {.path = "workspace[].layout.struts.bottom", .key = "layout.struts.bottom"},
        {.path = "workspace[].layout.scrolling.default_extent_fraction",
         .key = "layout.scrolling.default_extent_fraction"},
        {.path = "workspace[].layout.master.position", .key = "layout.master.position"},
        {.path = "workspace[].layout.master.default_width_fraction",
         .key = "layout.master.default_width_fraction"},
        {.path = "workspace[].layout.dwindle.preserve_split", .key = "layout.dwindle.preserve_split"},
        {.path = "workspace[].layout.new_exits_fullscreen", .key = "layout.new_exits_fullscreen"},
    }};

    for (const RuleFieldSpec& spec : kRuleFields) {
      const schema::Option* base = m_schema.find(spec.path);
      if (base == nullptr) {
        continue;
      }
      schema::Option option = *base;
      const schema_meta::FieldMeta meta = schema_meta::fieldMeta(spec.path);
      const nlohmann::json* value = jsonField(draft, spec.key);
      auto field = ui::column({
          .align = FlexAlign::Stretch,
          .gap = Style::spaceXs * scale,
          .paddingV = Style::spaceSm * scale,
          .fillWidth = true,
      });
      auto fieldTitle = ui::row({
          .align = FlexAlign::Center,
          .wrap = true,
          .gap = Style::spaceXs * scale,
          .fillWidth = true,
      });
      fieldTitle->addChild(makeLabel(
          meta.label.empty() ? std::string(spec.path) : meta.label, Style::fontSizeBody * scale,
          colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
      ));
      fieldTitle->addChild(makeBadge(
          value != nullptr ? "Set" : "Inherit",
          value != nullptr ? colorSpecFromRole(ColorRole::Primary, 0.16F)
                           : colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.55F),
          value != nullptr ? colorSpecFromRole(ColorRole::Primary)
                           : colorSpecFromRole(ColorRole::OnSurfaceVariant),
          scale
      ));
      field->addChild(std::move(fieldTitle));

      std::string caption = std::string(spec.path) + "  ·  " + std::string(schema::kindName(option.kind));
      if (option.min.has_value() && option.max.has_value()) {
        caption += "  ·  range " + formatNumber(*option.min) + ".." + formatNumber(*option.max);
      }
      if (!meta.unit.empty()) {
        caption += "  ·  " + meta.unit;
      }
      field->addChild(makeLabel(
          caption, Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
      if (!meta.description.empty()) {
        field->addChild(makeLabel(
            meta.description, Style::fontSizeCaption * scale,
            colorSpecFromRole(ColorRole::OnSurfaceVariant)
        ));
      }

      schema_form::Context context{
          .option = option,
          .value = value,
          .hasValue = value != nullptr,
          .managed = true,
          .enabled = true,
          .scale = scale,
          .unit = meta.unit,
          .defaultLabel = "Inherit",
          .stage =
              [this, key = std::string(spec.key)](const nlohmann::json& next) {
                if (!m_workspaceRuleDraft.has_value()) {
                  return;
                }
                jsonSetField(*m_workspaceRuleDraft, key, next);
                m_workspaceRuleError.clear();
                requestRebuild();
              },
          .clear =
              [this, key = std::string(spec.key)]() {
                if (!m_workspaceRuleDraft.has_value()) {
                  return;
                }
                jsonEraseField(*m_workspaceRuleDraft, key);
                m_workspaceRuleError.clear();
                requestRebuild();
              },
      };
      auto control = schema_form::buildControl(context);
      control->setFlexGrow(1.0F);
      auto controlRow = ui::row({
          .align = FlexAlign::Center,
          .gap = Style::spaceSm * scale,
          .fillWidth = true,
      });
      controlRow->addChild(std::move(control));
      if (value != nullptr
          && (option.kind == schema::Kind::EnumOrArray || option.kind == schema::Kind::FloatArray)) {
        controlRow->addChild(ui::button({
            .text = "Clear",
            .fontSize = Style::fontSizeMini * scale,
            .variant = ButtonVariant::Ghost,
            .minHeight = Style::controlHeightSm * scale,
            .paddingV = Style::spaceXs * scale,
            .paddingH = Style::spaceSm * scale,
            .radius = Style::scaledRadiusMd(scale),
            .onClick =
                [this, key = std::string(spec.key)]() {
                  if (!m_workspaceRuleDraft.has_value()) {
                    return;
                  }
                  jsonEraseField(*m_workspaceRuleDraft, key);
                  m_workspaceRuleError.clear();
                  requestRebuild();
                },
        }));
      }
      field->addChild(std::move(controlRow));
      form->addChild(std::move(field));
    }

    if (!m_workspaceRuleError.empty()) {
      form->addChild(makeLabel(
          m_workspaceRuleError, Style::fontSizeCaption * scale,
          colorSpecFromRole(ColorRole::Error)
      ));
    }

    auto formActions = ui::row({
        .align = FlexAlign::Center,
        .gap = Style::spaceSm * scale,
        .fillWidth = true,
    });
    formActions->addChild(ui::spacer());
    formActions->addChild(ui::button({
        .text = "Cancel",
        .fontSize = Style::fontSizeCaption * scale,
        .variant = ButtonVariant::Ghost,
        .minHeight = Style::controlHeightSm * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceSm * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick =
            [this]() {
              m_workspaceRuleDraft.reset();
              m_workspaceRuleEditKey.clear();
              m_workspaceRuleError.clear();
              requestRebuild();
            },
    }));
    formActions->addChild(ui::button({
        .text = "Save Rule",
        .fontSize = Style::fontSizeCaption * scale,
        .enabled = m_store.loaded(),
        .variant = ButtonVariant::Primary,
        .minHeight = Style::controlHeightSm * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceMd * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick =
            [this, ruleNameInput, ruleOutputInput]() {
              if (!m_workspaceRuleDraft.has_value()) {
                return;
              }
              if (ruleNameInput != nullptr) {
                const std::string trimmed = StringUtils::trim(ruleNameInput->value());
                m_workspaceRuleDraft->erase("index");
                if (trimmed.empty()) {
                  m_workspaceRuleDraft->erase("name");
                } else {
                  (*m_workspaceRuleDraft)["name"] = trimmed;
                }
              }
              if (ruleOutputInput != nullptr) {
                const std::string trimmed = StringUtils::trim(ruleOutputInput->value());
                if (trimmed.empty()) {
                  m_workspaceRuleDraft->erase("output");
                } else {
                  (*m_workspaceRuleDraft)["output"] = trimmed;
                }
              }
              const std::vector<std::string> existingKeys =
                  workspace_rules::validationSelectorKeys(m_workspaceRules);
              if (const std::optional<std::string> error = workspace_rules::validateSelector(
                      *m_workspaceRuleDraft, existingKeys, m_workspaceRuleEditKey
                  );
                  error.has_value()) {
                m_workspaceRuleError = *error;
                requestRebuild();
                return;
              }

              std::vector<nlohmann::json> updated = m_workspaceRules.managed;
              bool replaced = false;
              if (!m_workspaceRuleEditKey.empty()) {
                for (nlohmann::json& rule : updated) {
                  if (workspace_rules::selectorKey(rule) == m_workspaceRuleEditKey) {
                    rule = *m_workspaceRuleDraft;
                    replaced = true;
                    break;
                  }
                }
              }
              if (!replaced) {
                updated.push_back(*m_workspaceRuleDraft);
              }
              workspace_rules::setManagedRules(m_store, updated);
              m_workspaceRules.managed = std::move(updated);
              m_workspaceRuleDraft.reset();
              m_workspaceRuleEditKey.clear();
              m_workspaceRuleError.clear();
              m_applyNotice.clear();
              m_applyNoticeError = false;
              requestRebuild();
            },
    }));
    form->addChild(std::move(formActions));

    rulesSection->addChild(std::move(form));
    rulesSection->addChild(ui::separator({}));
  }

  }

  if (m_state.outputs.empty()) {
    Flex* outputs = addSection(*page, "Per-output layout", scale);
    outputs->addChild(makeLabel(
        "No outputs are available. Connect or enable an output on Displays to add per-output overrides.",
        Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
  } else {
    struct OutputRowSpec {
      std::string_view placeholder;
      std::string_view key;
    };
    static constexpr std::array<OutputRowSpec, 4> kOutputRows{{
        {.placeholder = "output.<name>.layout.mode", .key = "layout.mode"},
        {.placeholder = "output.<name>.layout.scrolling.default_extent_fraction",
         .key = "layout.scrolling.default_extent_fraction"},
        {.placeholder = "output.<name>.workspace_axis", .key = "workspace_axis"},
        {.placeholder = "output.<name>.cyclic_workspaces", .key = "cyclic_workspaces"},
    }};

    for (std::size_t index = 0; index < m_state.outputs.size(); ++index) {
      const umbriel::Output& output = m_state.outputs[index];
      std::vector<std::pair<schema::Option, schema_meta::FieldMeta>> rows;
      for (const OutputRowSpec& spec : kOutputRows) {
        schema::Option option;
        if (const schema::Option* base = m_schema.find(spec.placeholder); base != nullptr) {
          option = *base;
        }
        option.path = "output." + output.name + "." + std::string(spec.key);
        const schema_meta::FieldMeta meta = schema_meta::fieldMeta(spec.placeholder);
        if (matches(meta, option)) {
          rows.emplace_back(std::move(option), meta);
        }
      }
      if (rows.empty()) {
        continue;
      }

      const std::string key = "output:" + std::to_string(index) + ":" + output.name;
      Flex* card = addPageSection(*page, pillRow, output.name, key, expanded, scale, !searching);
      std::string outputCaption = output.description.empty() ? output.name : output.description;
      if (!output.mode.empty()) {
        outputCaption += "  ·  " + output.mode;
      }
      outputCaption += "  ·  per-output overrides inherit global values";
      card->addChild(makeLabel(
          outputCaption, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
      for (const auto& [option, meta] : rows) {
        addRow(*card, option, meta, resolveOutput(option), "Inherit");
        ++visibleRows;
      }
    }
  }

  {
    Flex* additional = nullptr;
    for (const schema::Option* option : additionalLeaves) {
      const schema_meta::FieldMeta meta = schema_meta::autoMeta(option->path);
      if (!matches(meta, *option)) {
        continue;
      }
      if (additional == nullptr) {
        additional = addPageSection(*page, pillRow, "Additional", "additional", expanded, scale, !searching);
      }
      addRow(*additional, *option, meta, resolveLayout(*option), "Default");
      ++visibleRows;
    }
  }
  hideEmptyPillRow(pillRow);

  if (visibleRows == 0 && m_schemaError.empty()) {
    Flex* empty = addSection(*page, "No layout settings", scale);
    empty->addChild(makeLabel(
        query.empty() ? "No Layout settings were found in the Umbriel schema."
                      : "No Layout settings match \"" + query + "\".",
        Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
  }

  Flex* integration = addSection(*page, "Apply", scale);
  addStatusRow(*integration, "Unapplied edits", hasPendingChanges() ? "Yes" : "No", scale);
  integration->addChild(makeLabel(
      "Reset Page removes layout.*, workspaces.*, overview.*, managed [[workspace]] rules, and per-output "
      "layout overrides. Workspace inventory and other output keys are kept, and colors are never edited here.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  auto actions = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  actions->addChild(ui::button({
      .text = "Reset Page",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = !m_schema.options.empty() && m_store.loaded(),
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { resetLayoutPage(); },
  }));
  actions->addChild(ui::spacer());
  actions->addChild(ui::button({
      .text = "Discard",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges(),
      .variant = ButtonVariant::Ghost,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { discardChanges(); },
  }));
  actions->addChild(ui::button({
      .text = "Apply",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges() && m_store.loaded(),
      .variant = ButtonVariant::Primary,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceMd * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { applyChanges(); },
  }));
  integration->addChild(std::move(actions));

  (void)renderer;
  return page;
}

void SettingsWindow::addWindowRuleField(
    Flex& parent, const window_rules::RuleField& field, const window_rules::GeometryKeys& geometry,
    nlohmann::json& draft, float scale
) {
  const std::string key = field.key;
  const bool positionLeaf = !geometry.positionTable.empty()
      && (key == geometry.positionTable + ".x" || key == geometry.positionTable + ".y");
  if (positionLeaf) {
    return;
  }
  const nlohmann::json* value = jsonField(draft, key);
  auto block = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceXs * scale,
      .paddingV = Style::spaceSm * scale,
      .fillWidth = true,
  });
  auto titleRow = ui::row({
      .align = FlexAlign::Center,
      .wrap = true,
      .gap = Style::spaceXs * scale,
      .fillWidth = true,
  });
  titleRow->addChild(makeLabel(
      field.meta.label.empty() ? key : field.meta.label, Style::fontSizeBody * scale,
      colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
  ));
  titleRow->addChild(makeBadge(
      value != nullptr ? "Set" : (field.group == "Match" ? "Any" : "Inherit"),
      value != nullptr ? colorSpecFromRole(ColorRole::Primary, 0.16F)
                       : colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.55F),
      value != nullptr ? colorSpecFromRole(ColorRole::Primary)
                       : colorSpecFromRole(ColorRole::OnSurfaceVariant),
      scale
  ));
  titleRow->addChild(ui::spacer());
  titleRow->addChild(ui::button({
      .text = "Clear",
      .fontSize = Style::fontSizeMini * scale,
      .enabled = value != nullptr,
      .variant = ButtonVariant::Ghost,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick =
          [this, key]() {
            if (!m_windowRuleDraft.has_value()) {
              return;
            }
            jsonEraseField(*m_windowRuleDraft, key);
            m_windowRuleError.clear();
            requestRebuild();
          },
  }));
  block->addChild(std::move(titleRow));

  std::string caption = field.path + "  ·  " + std::string(schema::kindName(field.option.kind));
  if (field.option.min.has_value() && field.option.max.has_value()) {
    caption += "  ·  range " + std::format("{}", *field.option.min) + ".." + std::format("{}", *field.option.max);
  }
  if (!field.meta.unit.empty()) {
    caption += "  ·  " + field.meta.unit;
  }
  block->addChild(makeLabel(caption, Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)));
  if (!field.meta.description.empty()) {
    block->addChild(makeLabel(
        field.meta.description, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
  }

  auto controlRow = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });

  const bool regexField = field.option.kind == schema::Kind::StringOrStringArray
      || field.option.format == "regex";
  if (regexField) {
    const bool wasArray = value != nullptr && value->is_array();
    std::string initial;
    if (value != nullptr) {
      initial = value->is_string() ? value->get<std::string>() : [&value]() {
        std::string joined;
        for (const nlohmann::json& item : *value) {
          if (!joined.empty()) {
            joined += "; ";
          }
          joined += item.is_string() ? item.get<std::string>() : item.dump();
        }
        return joined;
      }();
    }
    auto input = ui::input({
        .value = initial,
        .placeholder = std::string("ECMAScript regex; separate multiple with ;"),
        .fontSize = Style::fontSizeBody * scale,
        .controlHeight = Style::controlHeight * scale,
        .horizontalPadding = Style::spaceSm * scale,
        .clearButtonEnabled = true,
        .height = Style::controlHeight * scale,
        .flexGrow = 1.0F,
        .onSubmit =
            [this, key, wasArray, initial](const std::string& text) {
              if (!m_windowRuleDraft.has_value()) {
                return;
              }
              const std::string trimmed = StringUtils::trim(text);
              if (trimmed == initial) {
                return;
              }
              if (trimmed.empty()) {
                jsonEraseField(*m_windowRuleDraft, key);
                m_windowRuleError.clear();
                requestRebuild();
                return;
              }
              std::vector<std::string> patterns;
              std::string token;
              for (const char c : trimmed) {
                if (c == ';') {
                  const std::string part = StringUtils::trim(token);
                  if (!part.empty()) {
                    patterns.push_back(part);
                  }
                  token.clear();
                } else {
                  token.push_back(c);
                }
              }
              const std::string part = StringUtils::trim(token);
              if (!part.empty()) {
                patterns.push_back(part);
              }
              if (patterns.empty()) {
                jsonEraseField(*m_windowRuleDraft, key);
              } else if (wasArray || patterns.size() > 1) {
                nlohmann::json array = nlohmann::json::array();
                for (const std::string& pattern : patterns) {
                  array.push_back(pattern);
                }
                jsonSetField(*m_windowRuleDraft, key, array);
              } else {
                jsonSetField(*m_windowRuleDraft, key, patterns.front());
              }
              m_windowRuleError.clear();
              requestRebuild();
            },
        .submitOnFocusLoss = true,
    });
    input->setFlexGrow(1.0F);
    controlRow->addChild(std::move(input));
  } else if (key == "default_workspace" && field.option.kind == schema::Kind::IntOrString) {
    std::string initial;
    if (value != nullptr) {
      initial = value->is_string() ? value->get<std::string>() : value->dump();
    }
    auto input = ui::input({
        .value = initial,
        .placeholder = std::string("Index or name"),
        .fontSize = Style::fontSizeBody * scale,
        .controlHeight = Style::controlHeight * scale,
        .horizontalPadding = Style::spaceSm * scale,
        .clearButtonEnabled = true,
        .height = Style::controlHeight * scale,
        .flexGrow = 1.0F,
        .onSubmit =
            [this, key, option = field.option, initial](const std::string& text) {
              if (!m_windowRuleDraft.has_value()) {
                return;
              }
              const std::string trimmed = StringUtils::trim(text);
              if (trimmed == initial) {
                return;
              }
              if (trimmed.empty()) {
                jsonEraseField(*m_windowRuleDraft, key);
                m_windowRuleError.clear();
                requestRebuild();
                return;
              }
              int index = 0;
              const auto [end, error] =
                  std::from_chars(trimmed.data(), trimmed.data() + trimmed.size(), index);
              if (error == std::errc{} && end == trimmed.data() + trimmed.size()) {
                if ((option.min.has_value() && index < static_cast<int>(*option.min))
                    || (option.max.has_value() && index > static_cast<int>(*option.max))) {
                  m_windowRuleError = "Workspace index must be between "
                      + std::format("{}", option.min.value_or(1.0)) + " and "
                      + std::format("{}", option.max.value_or(64.0)) + ".";
                  requestRebuild();
                  return;
                }
                jsonSetField(*m_windowRuleDraft, key, index);
              } else {
                jsonSetField(*m_windowRuleDraft, key, trimmed);
              }
              m_windowRuleError.clear();
              requestRebuild();
            },
        .submitOnFocusLoss = true,
    });
    input->setFlexGrow(1.0F);
    controlRow->addChild(std::move(input));
  } else if (key == geometry.sizeArray && !geometry.sizeArray.empty()) {
    int width = 800;
    int height = 600;
    if (value != nullptr && value->is_array() && value->size() >= 2
        && (*value)[0].is_number() && (*value)[1].is_number()) {
      width = (*value)[0].get<int>();
      height = (*value)[1].get<int>();
    }
    const auto commitSize = [this, key, kind = field.option.kind](int component, int next) {
      if (!m_windowRuleDraft.has_value()) {
        return;
      }
      int currentWidth = 800;
      int currentHeight = 600;
      const auto found = m_windowRuleDraft->find(key);
      if (found != m_windowRuleDraft->end() && found->is_array() && found->size() >= 2
          && (*found)[0].is_number() && (*found)[1].is_number()) {
        currentWidth = (*found)[0].get<int>();
        currentHeight = (*found)[1].get<int>();
      }
      if (component == 0) {
        currentWidth = next;
      } else {
        currentHeight = next;
      }
      nlohmann::json array = nlohmann::json::array();
      if (kind == schema::Kind::FloatArray) {
        array.push_back(static_cast<double>(currentWidth));
        array.push_back(static_cast<double>(currentHeight));
      } else {
        array.push_back(currentWidth);
        array.push_back(currentHeight);
      }
      (*m_windowRuleDraft)[key] = std::move(array);
      m_windowRuleError.clear();
      requestRebuild();
    };
    controlRow->addChild(ui::stepper({
        .minValue = 1,
        .maxValue = 100000,
        .step = 1,
        .value = width,
        .scale = scale,
        .valueSuffix = std::string(" px"),
        .width = 160.0F * scale,
        .onValueCommitted = [commitSize](int next) { commitSize(0, next); },
    }));
    controlRow->addChild(ui::stepper({
        .minValue = 1,
        .maxValue = 100000,
        .step = 1,
        .value = height,
        .scale = scale,
        .valueSuffix = std::string(" px"),
        .width = 160.0F * scale,
        .onValueCommitted = [commitSize](int next) { commitSize(1, next); },
    }));
  } else {
    schema_form::Context context{
        .option = field.option,
        .value = value,
        .hasValue = value != nullptr,
        .managed = true,
        .enabled = true,
        .scale = scale,
        .unit = field.meta.unit,
        .defaultLabel = field.group == "Match" ? "Any" : "Inherit",
        .stage =
            [this, key](const nlohmann::json& next) {
              if (!m_windowRuleDraft.has_value()) {
                return;
              }
              jsonSetField(*m_windowRuleDraft, key, next);
              m_windowRuleError.clear();
              requestRebuild();
            },
        .clear =
            [this, key]() {
              if (!m_windowRuleDraft.has_value()) {
                return;
              }
              jsonEraseField(*m_windowRuleDraft, key);
              m_windowRuleError.clear();
              requestRebuild();
            },
    };
    auto control = schema_form::buildControl(context);
    control->setFlexGrow(1.0F);
    controlRow->addChild(std::move(control));
  }
  block->addChild(std::move(controlRow));
  parent.addChild(std::move(block));
}

void SettingsWindow::addWindowRulePositionField(
    Flex& parent, const window_rules::RuleField& field, nlohmann::json& draft, float scale
) {
  const std::string baseKey = field.key.substr(0, field.key.rfind('.'));
  const nlohmann::json* position = jsonField(draft, baseKey);
  const nlohmann::json* x = position != nullptr ? jsonField(*position, "x") : nullptr;
  const nlohmann::json* y = position != nullptr ? jsonField(*position, "y") : nullptr;
  const bool complete = x != nullptr && x->is_number_integer() && y != nullptr && y->is_number_integer();
  auto block = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceXs * scale,
      .paddingV = Style::spaceSm * scale,
      .fillWidth = true,
  });
  auto titleRow = ui::row({
      .align = FlexAlign::Center,
      .wrap = true,
      .gap = Style::spaceXs * scale,
      .fillWidth = true,
  });
  titleRow->addChild(makeLabel(
      "Position", Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
  ));
  titleRow->addChild(makeBadge(
      complete ? "Set" : "Inherit",
      complete ? colorSpecFromRole(ColorRole::Primary, 0.16F)
               : colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.55F),
      complete ? colorSpecFromRole(ColorRole::Primary) : colorSpecFromRole(ColorRole::OnSurfaceVariant),
      scale
  ));
  titleRow->addChild(ui::spacer());
  titleRow->addChild(ui::button({
      .text = "Clear",
      .fontSize = Style::fontSizeMini * scale,
      .enabled = position != nullptr,
      .variant = ButtonVariant::Ghost,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick =
          [this, baseKey]() {
            if (!m_windowRuleDraft.has_value()) {
              return;
            }
            jsonEraseField(*m_windowRuleDraft, baseKey);
            m_windowRuleError.clear();
            requestRebuild();
          },
  }));
  block->addChild(std::move(titleRow));
  block->addChild(makeLabel(
      field.path.substr(0, field.path.rfind('.')) + "  ·  usable-area coordinates",
      Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  block->addChild(makeLabel(
      "X and Y are committed together. The anchor is set separately.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  const auto commitPosition = [this, baseKey](bool xAxis, int next) {
    if (!m_windowRuleDraft.has_value()) {
      return;
    }
    int currentX = 0;
    int currentY = 0;
    if (const nlohmann::json* current = jsonField(*m_windowRuleDraft, baseKey);
        current != nullptr && current->is_object()) {
      if (const nlohmann::json* existing = jsonField(*current, "x");
          existing != nullptr && existing->is_number_integer()) {
        currentX = existing->get<int>();
      }
      if (const nlohmann::json* existing = jsonField(*current, "y");
          existing != nullptr && existing->is_number_integer()) {
        currentY = existing->get<int>();
      }
    }
    if (xAxis) {
      currentX = next;
    } else {
      currentY = next;
    }
    nlohmann::json& target = (*m_windowRuleDraft)[baseKey];
    if (!target.is_object()) {
      target = nlohmann::json::object();
    }
    target["x"] = currentX;
    target["y"] = currentY;
    if (!target.contains("anchor")) {
      target["anchor"] = "top_left";
    }
    m_windowRuleError.clear();
    requestRebuild();
  };
  auto row = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  row->addChild(ui::stepper({
      .minValue = -100000,
      .maxValue = 100000,
      .step = 1,
      .value = complete ? x->get<int>() : 0,
      .scale = scale,
      .valueSuffix = std::string(" px"),
      .width = 160.0F * scale,
      .onValueCommitted = [commitPosition](int next) { commitPosition(true, next); },
  }));
  row->addChild(ui::stepper({
      .minValue = -100000,
      .maxValue = 100000,
      .step = 1,
      .value = complete ? y->get<int>() : 0,
      .scale = scale,
      .valueSuffix = std::string(" px"),
      .width = 160.0F * scale,
      .onValueCommitted = [commitPosition](int next) { commitPosition(false, next); },
  }));
  block->addChild(std::move(row));
  parent.addChild(std::move(block));
}

std::unique_ptr<Node> SettingsWindow::buildWindowRuleEditor(float scale) {
  auto editor = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  if (!m_windowRuleDraft.has_value()) {
    return editor;
  }
  nlohmann::json& draft = *m_windowRuleDraft;
  const bool editing = m_windowRuleEditIndex.has_value();
  auto heading = ui::row({
      .align = FlexAlign::Center,
      .wrap = true,
      .gap = Style::spaceXs * scale,
      .fillWidth = true,
  });
  heading->addChild(makeLabel(
      editing ? "Edit window rule" : "New window rule", Style::fontSizeTitle * scale,
      colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
  ));
  heading->addChild(makeBadge(
      editing ? "Editing" : "New", colorSpecFromRole(ColorRole::Primary, 0.16F),
      colorSpecFromRole(ColorRole::Primary), scale
  ));
  editor->addChild(std::move(heading));
  editor->addChild(makeLabel(
      "Rule properties are staged until Apply. Empty properties inherit Umbriel's normal behavior.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  const std::vector<window_rules::RuleField> fields = window_rules::fieldCatalog(m_schema);
  const window_rules::GeometryKeys geometry = window_rules::geometryKeys(m_schema);
  if (fields.empty()) {
    editor->addChild(makeLabel(
        m_schemaError.empty() ? "The installed schema does not expose window_rule fields."
                              : m_schemaError,
        Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Error)
    ));
  }
  static constexpr std::array<std::string_view, 5> kGroups{
      "Match", "Opening", "Live appearance", "Live behavior", "Other"};
  for (const std::string_view group : kGroups) {
    const bool hasGroup = std::ranges::any_of(fields, [group, &geometry](const window_rules::RuleField& field) {
      const bool positionLeaf = !geometry.positionTable.empty()
          && field.key == geometry.positionTable + ".y";
      return field.group == group && !positionLeaf;
    });
    if (!hasGroup) {
      continue;
    }
    editor->addChild(ui::separator({}));
    editor->addChild(makeLabel(
        group == "Opening" ? "Opening properties" : group, Style::fontSizeBody * scale,
        colorSpecFromRole(ColorRole::Primary), FontWeight::Bold
    ));
    for (const window_rules::RuleField& field : fields) {
      if (field.group != group) {
        continue;
      }
      if (!geometry.positionTable.empty() && field.key == geometry.positionTable + ".x") {
        addWindowRulePositionField(*editor, field, draft, scale);
      } else {
        addWindowRuleField(*editor, field, geometry, draft, scale);
      }
    }
    if (group == "Match" && !window_rules::hasSelectors(draft)) {
      editor->addChild(makeLabel(
          "This rule has no match selectors and would affect every window.",
          Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Secondary)
      ));
    }
  }

  if (!m_windowRuleError.empty()) {
    editor->addChild(makeLabel(
        m_windowRuleError, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Error)
    ));
  }

  auto actions = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  actions->addChild(ui::spacer());
  actions->addChild(ui::button({
      .text = "Cancel",
      .fontSize = Style::fontSizeCaption * scale,
      .variant = ButtonVariant::Ghost,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick =
          [this]() {
            m_windowRuleDraft.reset();
            m_windowRuleEditIndex.reset();
            m_windowRuleEditFingerprint.clear();
            m_windowRuleError.clear();
            requestRebuild();
          },
  }));
  actions->addChild(ui::button({
      .text = "Save Rule",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = m_store.loaded() && !fields.empty(),
      .variant = ButtonVariant::Primary,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceMd * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick =
          [this]() {
            if (!m_windowRuleDraft.has_value()) {
              return;
            }
            nlohmann::json cleaned = *m_windowRuleDraft;
            window_rules::pruneEmpty(cleaned);
            if (const std::optional<std::string> error =
                    window_rules::validateRule(cleaned, m_schema);
                error.has_value()) {
              m_windowRuleError = *error;
              requestRebuild();
              return;
            }
            std::vector<nlohmann::json> updated = m_windowRules.managed;
            bool replaced = false;
            if (m_windowRuleEditIndex.has_value()) {
              if (*m_windowRuleEditIndex >= updated.size()
                  || window_rules::fingerprint(updated[*m_windowRuleEditIndex])
                      != m_windowRuleEditFingerprint) {
                m_windowRuleError =
                    "The managed rule list changed. Cancel the editor and reopen the rule.";
                requestRebuild();
                return;
              }
              updated[*m_windowRuleEditIndex] = cleaned;
              replaced = true;
            }
            if (!replaced) {
              updated.push_back(cleaned);
            }
            window_rules::setManagedRules(m_store, updated);
            m_windowRules.managed = std::move(updated);
            m_windowRuleDraft.reset();
            m_windowRuleEditIndex.reset();
            m_windowRuleEditFingerprint.clear();
            m_windowRuleError.clear();
            m_windowRuleCaptureNotice.clear();
            m_applyNotice.clear();
            m_applyNoticeError = false;
            requestRebuild();
          },
  }));
  editor->addChild(std::move(actions));
  return editor;
}

std::unique_ptr<Node> SettingsWindow::buildWindowRulePicker(float scale) {
  auto picker = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  picker->addChild(makeLabel(
      "Detect from open windows", Style::fontSizeTitle * scale, colorSpecFromRole(ColorRole::OnSurface),
      FontWeight::Bold
  ));
  picker->addChild(makeLabel(
      "This is a snapshot from `umbriel windows --json`; Umbriel has no compositor-side picker. The settings "
      "window itself is hidden from the list.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  auto captureRow = ui::row({
      .align = FlexAlign::Center,
      .wrap = true,
      .gap = Style::spaceMd * scale,
      .fillWidth = true,
  });
  const auto addCapture = [this, &captureRow, scale](
                              std::string_view label, bool window_rules::CaptureOptions::*member
                          ) {
    captureRow->addChild(ui::checkbox({
        .checked = m_windowRuleCapture.*member,
        .scale = scale,
        .onChange = [this, member](bool checked) { m_windowRuleCapture.*member = checked; },
    }));
    captureRow->addChild(makeLabel(
        label, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
  };
  addCapture("Application ID", &window_rules::CaptureOptions::appId);
  addCapture("Size", &window_rules::CaptureOptions::size);
  addCapture("Position", &window_rules::CaptureOptions::position);
  addCapture("Title", &window_rules::CaptureOptions::title);
  addCapture("XDG tag", &window_rules::CaptureOptions::tag);
  addCapture("Content type", &window_rules::CaptureOptions::contentType);
  addCapture("Output", &window_rules::CaptureOptions::output);
  addCapture("Dialog", &window_rules::CaptureOptions::dialog);
  addCapture("Force floating", &window_rules::CaptureOptions::forceFloating);
  picker->addChild(std::move(captureRow));
  picker->addChild(makeLabel(
      "Defaults capture the exact application ID and, for floating windows that are not fullscreen or "
      "maximized, the pixel size. Title, tag, content type, output, position, and dialog are opt-in. "
      "Position is relative to the output's usable area.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  auto pickerActions = ui::row({
      .align = FlexAlign::Center,
      .wrap = true,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  pickerActions->addChild(ui::button({
      .text = "Refresh",
      .fontSize = Style::fontSizeCaption * scale,
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick =
          [this]() {
            refreshWindowRuleWindows();
            requestRebuild();
          },
  }));
  pickerActions->addChild(ui::spacer());
  pickerActions->addChild(ui::checkbox({
      .checked = m_windowRuleShowHidden,
      .scale = scale,
      .onChange =
          [this](bool checked) {
            m_windowRuleShowHidden = checked;
            requestRebuild();
          },
  }));
  pickerActions->addChild(makeLabel(
      "Show hidden", Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  pickerActions->addChild(ui::button({
      .text = "Cancel",
      .fontSize = Style::fontSizeCaption * scale,
      .variant = ButtonVariant::Ghost,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick =
          [this]() {
            m_windowRulePickerOpen = false;
            m_windowRuleCaptureNotice.clear();
            requestRebuild();
          },
  }));
  picker->addChild(std::move(pickerActions));

  if (!m_windowRuleWindowsError.empty()) {
    picker->addChild(makeLabel(
        m_windowRuleWindowsError, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Error)
    ));
  }
  if (!m_windowRuleCaptureNotice.empty()) {
    picker->addChild(makeLabel(
        m_windowRuleCaptureNotice, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Primary)
    ));
  }

  const std::string query = m_searchQuery;
  const int settingsPid = static_cast<int>(::getpid());
  std::size_t visible = 0;
  for (const window_rules::WindowInfo& window : m_windowRuleWindows) {
    if (window.appId == "dev.noctalia.UmbrielSettings" || window.pid == settingsPid) {
      continue;
    }
    if (!m_windowRuleShowHidden && !window.visible) {
      continue;
    }
    const std::string title = window.title.empty()
        ? (window.appId.empty() ? std::string("Untitled window") : window.appId)
        : window.title;
    if (!query.empty() && !StringUtils::containsInsensitive(title, query)
        && !StringUtils::containsInsensitive(window.appId, query)
        && !StringUtils::containsInsensitive(window.output, query)) {
      continue;
    }
    ++visible;
    const bool geometryEligible = window.floating && !window.fullscreen && !window.maximized
        && !window.maximizedToEdges && window.w > 0 && window.h > 0;
    auto row = ui::row({
        .align = FlexAlign::Center,
        .gap = Style::spaceSm * scale,
        .paddingV = Style::spaceXs * scale,
        .fillWidth = true,
    });
    row->addChild(ui::glyph({
        .glyph = "window",
        .glyphSize = 20.0F * scale,
        .color = colorSpecFromRole(ColorRole::Primary),
    }));
    auto text = ui::column({
        .align = FlexAlign::Stretch,
        .gap = 1.0F * scale,
        .flexGrow = 1.0F,
    });
    auto titleRow = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * scale,
    });
    titleRow->addChild(makeLabel(
        title, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
    ));
    titleRow->addChild(makeBadge(
        window.floating ? "Float" : "Tile",
        window.floating ? colorSpecFromRole(ColorRole::Primary, 0.16F)
                        : colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.55F),
        window.floating ? colorSpecFromRole(ColorRole::Primary)
                        : colorSpecFromRole(ColorRole::OnSurfaceVariant),
        scale
    ));
    if (window.focused) {
      titleRow->addChild(makeBadge(
          "Focused", colorSpecFromRole(ColorRole::Secondary, 0.16F),
          colorSpecFromRole(ColorRole::Secondary), scale
      ));
    }
    if (window.xwayland) {
      titleRow->addChild(makeBadge(
          "Xwayland", colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.55F),
          colorSpecFromRole(ColorRole::OnSurfaceVariant), scale
      ));
    }
    if (!geometryEligible) {
      titleRow->addChild(makeBadge(
          "No geometry", colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.55F),
          colorSpecFromRole(ColorRole::OnSurfaceVariant), scale
      ));
    }
    text->addChild(std::move(titleRow));
    std::string detail = window.appId.empty() ? "No app id" : window.appId;
    if (!window.output.empty()) {
      detail += "  ·  " + window.output;
    }
    detail += "  ·  " + std::to_string(window.w) + "×" + std::to_string(window.h);
    if (!window.workspace.empty()) {
      detail += "  ·  " + window.workspace;
    }
    text->addChild(makeLabel(
        detail, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    row->addChild(std::move(text));
    row->addChild(ui::button({
        .text = "Use",
        .fontSize = Style::fontSizeMini * scale,
        .variant = ButtonVariant::Primary,
        .minHeight = Style::controlHeightSm * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceSm * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick =
            [this, window]() {
              const auto area = m_windowRuleUsableAreas.find(window.output);
              std::optional<window_rules::UsableArea> usable;
              if (area != m_windowRuleUsableAreas.end()) {
                usable = area->second;
              }
              const window_rules::GeometryKeys keys = window_rules::geometryKeys(m_schema);
              nlohmann::json rule = window_rules::detectRule(window, usable, m_schema, m_windowRuleCapture);
              if (!window_rules::hasSelectors(rule)) {
                m_windowRuleCaptureNotice =
                    "No selector was captured. Enable Application ID or Title, or enter the rule manually.";
                requestRebuild();
                return;
              }
              const bool geometryEligible = window.floating && !window.fullscreen && !window.maximized
                  && !window.maximizedToEdges && window.w > 0 && window.h > 0;
              std::string notice = "Captured "
                  + (window.appId.empty() ? window.title : window.appId) + ".";
              if ((m_windowRuleCapture.size || m_windowRuleCapture.position) && !geometryEligible) {
                notice += " Geometry was skipped because the window is tiled, fullscreen, or maximized.";
              } else {
                if (m_windowRuleCapture.size && !keys.hasSize()) {
                  notice += " The installed schema exposes no floating-size key.";
                }
                if (m_windowRuleCapture.position
                    && (!keys.hasPosition() || !usable.has_value())) {
                  notice += " Position was skipped because no usable-area geometry was available.";
                }
              }
              m_windowRuleDraft = std::move(rule);
              m_windowRuleEditIndex.reset();
              m_windowRuleEditFingerprint.clear();
              m_windowRuleError.clear();
              m_windowRulePickerOpen = false;
              m_windowRuleCaptureNotice = std::move(notice);
              requestRebuild();
            },
    }));
    picker->addChild(std::move(row));
    picker->addChild(ui::separator({}));
  }
  if (visible == 0) {
    picker->addChild(makeLabel(
        query.empty() ? (m_windowRuleWindows.empty()
                             ? "No windows were reported by Umbriel."
                             : "No windows are available with the current filter.")
                      : "No windows match \"" + query + "\".",
        Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
  }
  return picker;
}

std::unique_ptr<Node> SettingsWindow::buildWindowRulesPage(Renderer& renderer, float scale) {
  auto page = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceMd * scale,
  });

  addGeneralNotice(*page, scale);

  page->addChild(buildPageHero(
      "window", "Window Rules",
      "Managed rules match windows by app ID or title and override opening size, position, workspace, and "
      "live properties. Inherited rules stay in config.toml and are read-only here.",
      scale
  ));

  const bool hasWindowRuleSchema = std::ranges::any_of(
      m_schema.options, [](const schema::Option& option) {
        return option.path == "window_rule" || option.path.starts_with("window_rule[].");
      }
  );
  const window_rules::Classification classification =
      window_rules::classifyEffective(m_windowRules);
  const std::string query = m_searchQuery;

  Flex* status = addSection(*page, "Status", scale);
  addStatusRow(*status, "Managed rules", std::to_string(m_windowRules.managed.size()), scale);
  addStatusRow(*status, "Inherited rules", std::to_string(classification.inheritedCount), scale);
  addStatusRow(*status, "Effective rules", std::to_string(m_windowRules.effective.size()), scale);
  if (!m_windowRulesError.empty()) {
    status->addChild(makeLabel(
        m_windowRulesError, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Error)
    ));
  }
  if (!m_schemaError.empty()) {
    status->addChild(makeLabel(
        m_schemaError, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Error)
    ));
  }
  if (!hasWindowRuleSchema && m_schemaError.empty()) {
    status->addChild(makeLabel(
        "The installed Umbriel schema does not expose window_rule fields. Upgrade Umbriel to edit window rules.",
        Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Error)
    ));
  }
  if (!m_windowRuleCaptureNotice.empty()) {
    status->addChild(makeLabel(
        m_windowRuleCaptureNotice, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Primary)
    ));
  }
  status->addChild(makeLabel(
      "Managed rules are appended through the optional include. A rule defined later in config.toml or "
      "another include is evaluated after these and wins conflicting fields. Inherited rules cannot be "
      "edited or disabled from here; copy one to create a managed rule.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  status->addChild(makeLabel(
      "Umbriel window rules have no enabled flag or description. Removing a managed rule is the only way to "
      "disable it.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  if (m_windowRuleDraft.has_value()) {
    Flex* editorCard = addSection(
        *page, m_windowRuleEditIndex.has_value() ? "Edit window rule" : "New window rule", scale
    );
    editorCard->addChild(buildWindowRuleEditor(scale));
  } else if (m_windowRulePickerOpen) {
    Flex* pickerCard = addSection(*page, "Detect window", scale);
    pickerCard->addChild(buildWindowRulePicker(scale));
  } else {
    std::vector<std::optional<std::size_t>> managedEffectiveIndices(m_windowRules.managed.size());
    std::vector<bool> usedEffective(m_windowRules.effective.size(), false);
    for (std::size_t index = 0; index < m_windowRules.managed.size(); ++index) {
      const std::string key = window_rules::fingerprint(m_windowRules.managed[index]);
      for (std::size_t effective = 0; effective < m_windowRules.effective.size(); ++effective) {
        if (usedEffective[effective] || classification.origins[effective] != window_rules::Origin::Managed) {
          continue;
        }
        if (window_rules::fingerprint(m_windowRules.effective[effective]) == key) {
          managedEffectiveIndices[index] = effective;
          usedEffective[effective] = true;
          break;
        }
      }
    }
    const auto inheritedFollows = [&](std::size_t index) {
      if (index >= managedEffectiveIndices.size() || !managedEffectiveIndices[index].has_value()) {
        return false;
      }
      const std::size_t start = *managedEffectiveIndices[index];
      for (std::size_t effective = start + 1; effective < classification.origins.size(); ++effective) {
        if (classification.origins[effective] == window_rules::Origin::Inherited) {
          return true;
        }
      }
      return false;
    };
    const auto managedPrecedes = [&](std::size_t effectiveIndex) {
      for (std::size_t effective = 0; effective < effectiveIndex; ++effective) {
        if (classification.origins[effective] == window_rules::Origin::Managed) {
          return true;
        }
      }
      return false;
    };
    const auto ruleMatchesSearch = [&query](const nlohmann::json& rule) {
      if (query.empty()) {
        return true;
      }
      return StringUtils::containsInsensitive(window_rules::ruleSummary(rule), query)
          || StringUtils::containsInsensitive(rule.dump(), query);
    };

    Flex* managedCard = addSection(*page, "Managed rules", scale);
    managedCard->addChild(makeLabel(
        "Ordered top to bottom. Later managed rules win among managed rules; inherited rules can still win.",
        Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    std::size_t visibleManaged = 0;
    for (std::size_t index = 0; index < m_windowRules.managed.size(); ++index) {
      const nlohmann::json& rule = m_windowRules.managed[index];
      if (!ruleMatchesSearch(rule)) {
        continue;
      }
      ++visibleManaged;
      auto card = ui::column({
          .align = FlexAlign::Stretch,
          .gap = Style::spaceXs * scale,
          .paddingV = Style::spaceSm * scale,
          .fillWidth = true,
      });
      auto titleRow = ui::row({
          .align = FlexAlign::Center,
          .wrap = true,
          .gap = Style::spaceXs * scale,
          .fillWidth = true,
      });
      titleRow->addChild(makeLabel(
          window_rules::ruleSummary(rule), Style::fontSizeBody * scale,
          colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
      ));
      titleRow->addChild(makeBadge(
          "Managed", colorSpecFromRole(ColorRole::Primary, 0.16F),
          colorSpecFromRole(ColorRole::Primary), scale
      ));
      if (!window_rules::hasSelectors(rule)) {
        titleRow->addChild(makeBadge(
            "Matches all", colorSpecFromRole(ColorRole::Secondary, 0.16F),
            colorSpecFromRole(ColorRole::Secondary), scale
        ));
      }
      if (inheritedFollows(index)) {
        titleRow->addChild(makeBadge(
            "Later", colorSpecFromRole(ColorRole::ErrorContainer, 0.3F),
            colorSpecFromRole(ColorRole::Error), scale
        ));
      }
      titleRow->addChild(ui::spacer());
      titleRow->addChild(ui::button({
          .text = "Edit",
          .fontSize = Style::fontSizeMini * scale,
          .variant = ButtonVariant::Ghost,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick =
              [this, rule, index]() {
                m_windowRuleDraft = rule;
                m_windowRuleEditIndex = index;
                m_windowRuleEditFingerprint = window_rules::fingerprint(rule);
                m_windowRuleError.clear();
                requestRebuild();
              },
      }));
      titleRow->addChild(ui::button({
          .text = "Duplicate",
          .fontSize = Style::fontSizeMini * scale,
          .variant = ButtonVariant::Ghost,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick =
              [this, rule, index]() {
                std::vector<nlohmann::json> updated = m_windowRules.managed;
                if (index > updated.size()) {
                  return;
                }
                updated.insert(updated.begin() + static_cast<std::ptrdiff_t>(index + 1), rule);
                window_rules::setManagedRules(m_store, updated);
                m_windowRules.managed = std::move(updated);
                m_applyNotice.clear();
                m_applyNoticeError = false;
                requestRebuild();
              },
      }));
      titleRow->addChild(ui::button({
          .text = "Delete",
          .fontSize = Style::fontSizeMini * scale,
          .variant = ButtonVariant::Ghost,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick =
              [this, index]() {
                if (index >= m_windowRules.managed.size()) {
                  return;
                }
                std::vector<nlohmann::json> updated = m_windowRules.managed;
                updated.erase(updated.begin() + static_cast<std::ptrdiff_t>(index));
                window_rules::setManagedRules(m_store, updated);
                m_windowRules.managed = std::move(updated);
                m_applyNotice.clear();
                m_applyNoticeError = false;
                requestRebuild();
              },
      }));
      titleRow->addChild(ui::button({
          .text = "Move Up",
          .fontSize = Style::fontSizeMini * scale,
          .enabled = index > 0,
          .variant = ButtonVariant::Ghost,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick =
              [this, index]() {
                if (index == 0 || index >= m_windowRules.managed.size()) {
                  return;
                }
                std::vector<nlohmann::json> updated = m_windowRules.managed;
                std::swap(updated[index], updated[index - 1]);
                window_rules::setManagedRules(m_store, updated);
                m_windowRules.managed = std::move(updated);
                m_applyNotice.clear();
                m_applyNoticeError = false;
                requestRebuild();
              },
      }));
      titleRow->addChild(ui::button({
          .text = "Move Down",
          .fontSize = Style::fontSizeMini * scale,
          .enabled = index + 1 < m_windowRules.managed.size(),
          .variant = ButtonVariant::Ghost,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick =
              [this, index]() {
                if (index + 1 >= m_windowRules.managed.size()) {
                  return;
                }
                std::vector<nlohmann::json> updated = m_windowRules.managed;
                std::swap(updated[index], updated[index + 1]);
                window_rules::setManagedRules(m_store, updated);
                m_windowRules.managed = std::move(updated);
                m_applyNotice.clear();
                m_applyNoticeError = false;
                requestRebuild();
              },
      }));
      card->addChild(std::move(titleRow));
      card->addChild(makeLabel(
          rule.dump(), Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
      managedCard->addChild(std::move(card));
      managedCard->addChild(ui::separator({}));
    }
    if (visibleManaged == 0) {
      managedCard->addChild(makeLabel(
          query.empty() ? "No managed window rules." : "No managed window rules match \"" + query + "\".",
          Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
    }
    auto managedActions = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceSm * scale,
        .fillWidth = true,
    });
    managedActions->addChild(ui::button({
        .text = "Add Rule",
        .fontSize = Style::fontSizeCaption * scale,
        .enabled = hasWindowRuleSchema && m_store.loaded(),
        .variant = ButtonVariant::Primary,
        .minHeight = Style::controlHeightSm * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceSm * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick =
            [this]() {
              m_windowRuleDraft = nlohmann::json::object();
              m_windowRuleEditIndex.reset();
              m_windowRuleEditFingerprint.clear();
              m_windowRuleError.clear();
              m_windowRuleCaptureNotice.clear();
              requestRebuild();
            },
    }));
    managedActions->addChild(ui::button({
        .text = "Detect Window",
        .fontSize = Style::fontSizeCaption * scale,
        .enabled = hasWindowRuleSchema && m_store.loaded(),
        .variant = ButtonVariant::Outline,
        .minHeight = Style::controlHeightSm * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceSm * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick =
            [this]() {
              m_windowRulePickerOpen = true;
              m_windowRuleCaptureNotice.clear();
              refreshWindowRuleWindows();
              requestRebuild();
            },
    }));
    managedActions->addChild(ui::spacer());
    if (visibleManaged > 0) {
      managedActions->addChild(makeLabel(
          std::to_string(visibleManaged) + (visibleManaged == 1 ? " rule" : " rules"),
          Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
    }
    managedCard->addChild(std::move(managedActions));

    Flex* inheritedCard = addSection(*page, "Inherited rules", scale);
    inheritedCard->addChild(makeLabel(
        "These rules are defined in config.toml or another include. They are shown read-only and stay in "
        "the file that owns them.",
        Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    std::size_t visibleInherited = 0;
    for (std::size_t index = 0; index < m_windowRules.effective.size(); ++index) {
      if (classification.origins[index] != window_rules::Origin::Inherited) {
        continue;
      }
      const nlohmann::json& rule = m_windowRules.effective[index];
      if (!ruleMatchesSearch(rule)) {
        continue;
      }
      ++visibleInherited;
      auto card = ui::column({
          .align = FlexAlign::Stretch,
          .gap = Style::spaceXs * scale,
          .paddingV = Style::spaceSm * scale,
          .fillWidth = true,
      });
      auto titleRow = ui::row({
          .align = FlexAlign::Center,
          .wrap = true,
          .gap = Style::spaceXs * scale,
          .fillWidth = true,
      });
      titleRow->addChild(makeLabel(
          window_rules::ruleSummary(rule), Style::fontSizeBody * scale,
          colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
      ));
      titleRow->addChild(makeBadge(
          "Inherited", colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.65F),
          colorSpecFromRole(ColorRole::OnSurfaceVariant), scale
      ));
      if (!window_rules::hasSelectors(rule)) {
        titleRow->addChild(makeBadge(
            "Matches all", colorSpecFromRole(ColorRole::Secondary, 0.16F),
            colorSpecFromRole(ColorRole::Secondary), scale
        ));
      }
      if (managedPrecedes(index)) {
        titleRow->addChild(makeBadge(
            "Later", colorSpecFromRole(ColorRole::ErrorContainer, 0.3F),
            colorSpecFromRole(ColorRole::Error), scale
        ));
      }
      titleRow->addChild(ui::spacer());
      titleRow->addChild(ui::button({
          .text = "Copy to managed",
          .fontSize = Style::fontSizeMini * scale,
          .variant = ButtonVariant::Outline,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick =
              [this, rule]() {
                std::vector<nlohmann::json> updated = m_windowRules.managed;
                updated.push_back(rule);
                window_rules::setManagedRules(m_store, updated);
                m_windowRules.managed = std::move(updated);
                m_windowRuleCaptureNotice =
                    "Copied the inherited rule to managed rules. Review it, then press Apply.";
                m_applyNotice.clear();
                m_applyNoticeError = false;
                requestRebuild();
              },
      }));
      card->addChild(std::move(titleRow));
      card->addChild(makeLabel(
          rule.dump(), Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
      inheritedCard->addChild(std::move(card));
      inheritedCard->addChild(ui::separator({}));
    }
    if (visibleInherited == 0) {
      inheritedCard->addChild(makeLabel(
          query.empty() ? "No inherited window rules."
                        : "No inherited window rules match \"" + query + "\".",
          Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
    }
  }

  Flex* integration = addSection(*page, "Apply", scale);
  addStatusRow(*integration, "Unapplied edits", hasPendingChanges() ? "Yes" : "No", scale);
  integration->addChild(makeLabel(
      "Window rules are written as [[window_rule]] entries in the managed file. Nothing is written until "
      "Apply; Apply validates the candidate with Umbriel before publishing.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  auto actions = ui::row({
      .align = FlexAlign::Center,
      .wrap = true,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  actions->addChild(ui::button({
      .text = "Remove Managed Rules",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = m_store.loaded()
          && (!m_windowRules.managed.empty() || m_store.contains("window_rule")),
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { resetWindowRules(); },
  }));
  actions->addChild(ui::spacer());
  actions->addChild(ui::button({
      .text = "Discard",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges(),
      .variant = ButtonVariant::Ghost,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { discardChanges(); },
  }));
  actions->addChild(ui::button({
      .text = "Apply",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges() && m_store.loaded(),
      .variant = ButtonVariant::Primary,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceMd * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { applyChanges(); },
  }));
  integration->addChild(std::move(actions));

  (void)renderer;
  return page;
}

std::unique_ptr<Node> SettingsWindow::buildHotCornersPage(Renderer& renderer, float scale) {
  auto page = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceMd * scale,
  });

  addGeneralNotice(*page, scale);

  page->addChild(buildPageHero(
      "corner-down-right", "Hot Corners",
      "Each corner can run an Umbriel action or a spawn command after an optional delay. Disabled corners "
      "do nothing, and an empty action is ignored even when the corner is enabled.",
      scale
  ));

  const bool controlsEnabled =
      m_schemaError.empty() && m_hotCornersError.empty() && m_store.loaded();
  const auto storeValueFor = [this](std::string_view path) -> std::optional<nlohmann::json> {
    if (const toml::node* node = m_store.get(path); node != nullptr) {
      nlohmann::json value = schema_values::tomlToJson(*node);
      if (!value.is_null()) {
        return value;
      }
    }
    return std::nullopt;
  };
  const auto resolve = [&](const schema::Option& option) {
    const auto baseline = m_hotCornersBaseline.find(option.path);
    return schema_values::resolveOrigin(
        option, storeValueFor(option.path),
        baseline == m_hotCornersBaseline.end() ? std::nullopt
                                               : std::optional<nlohmann::json>(baseline->second),
        m_hotCornersSnapshot.values
    );
  };

  const std::vector<const schema::Option*> leaves = m_schema.leaves("hot_corners");
  std::size_t managedCount = 0;
  std::size_t pendingCount = 0;
  std::size_t inactiveCount = 0;
  for (const schema::Option* option : leaves) {
    if (m_store.contains(option->path)) {
      ++managedCount;
    }
    switch (resolve(*option).origin) {
    case schema_values::Origin::PendingReset:
      ++pendingCount;
      break;
    case schema_values::Origin::NotActive:
      ++inactiveCount;
      break;
    default:
      break;
    }
  }

  const std::string schemaLabel = m_schemaError.empty()
      ? (m_schema.version.empty() ? std::string("Loaded") : m_schema.version
            + (m_schema.revision.empty() ? std::string{} : " · " + m_schema.revision))
      : std::string("Unavailable");
  Flex* status = addSection(*page, "Status", scale);
  addStatusRow(*status, "Schema", schemaLabel, scale, true);
  addStatusRow(*status, "Hot corner leaves", std::to_string(leaves.size()), scale);
  addStatusRow(*status, "Managed", std::to_string(managedCount), scale);
  addStatusRow(*status, "Pending reset", std::to_string(pendingCount), scale);
  addStatusRow(*status, "Not active", std::to_string(inactiveCount), scale);
  auto statusActions = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  statusActions->addChild(ui::spacer());
  statusActions->addChild(ui::button({
      .text = "Refresh",
      .fontSize = Style::fontSizeCaption * scale,
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() {
        loadSchema();
        refreshHotCorners();
        requestRebuild();
      },
  }));
  status->addChild(std::move(statusActions));
  status->addChild(makeLabel(
      "Managed keys are written sparsely to umbriel-settings.toml. Delays are in milliseconds and actions "
      "use the same syntax as keybind actions.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  if (!m_schemaError.empty() || !m_hotCornersError.empty()) {
    const std::string error = !m_schemaError.empty() ? m_schemaError : m_hotCornersError;
    auto notice = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * scale,
        .padding = Style::spaceMd * scale,
        .fill = colorSpecFromRole(ColorRole::ErrorContainer, 0.55F),
        .radius = Style::scaledRadiusMd(scale),
        .border = colorSpecFromRole(ColorRole::Error, 0.55F),
        .borderWidth = Style::borderWidth,
    });
    notice->addChild(makeLabel(
        m_schemaError.empty() ? "Hot Corners values unavailable" : "Hot Corners schema unavailable",
        Style::fontSizeBody * scale,
        colorSpecFromRole(ColorRole::OnErrorContainer), FontWeight::Bold
    ));
    notice->addChild(makeLabel(
        error, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnErrorContainer)
    ));
    page->addChild(std::move(notice));
  }


  const auto clearNotice = [this]() {
    m_applyNotice.clear();
    m_applyNoticeError = false;
  };
  const auto stageValue = [this, clearNotice](std::string_view path, const nlohmann::json& value) {
    if (!m_store.loaded()) {
      return;
    }
    if (value.is_boolean()) {
      m_store.setBool(path, value.get<bool>());
    } else if (value.is_number_integer()) {
      m_store.setInt(path, value.get<int>());
    } else if (value.is_number()) {
      m_store.setDouble(path, value.get<double>());
    } else if (value.is_string()) {
      m_store.setString(path, value.get<std::string>());
    }
    clearNotice();
    requestRebuild();
  };
  const auto formatNumber = [](double value) {
    std::string text = std::format("{:.3F}", value);
    while (!text.empty() && text.back() == '0') {
      text.pop_back();
    }
    if (!text.empty() && text.back() == '.') {
      text.pop_back();
    }
    return text;
  };

  const auto addRow = [&](Flex& body, const schema::Option& option) {
    const schema_meta::FieldMeta meta = schema_meta::fieldMeta(option.path);
    const schema_values::Resolution resolution = resolve(option);
    const bool canReset = resolution.origin == schema_values::Origin::Managed
        || resolution.origin == schema_values::Origin::PendingReset
        || resolution.origin == schema_values::Origin::NotActive;
    const bool isAction = option.path.ends_with(".action");

    auto row = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * scale,
        .paddingV = Style::spaceSm * scale,
        .fillWidth = true,
    });
    auto titleRow = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * scale,
        .fillWidth = true,
    });
    titleRow->addChild(makeLabel(
        meta.label.empty() ? option.path : meta.label, Style::fontSizeBody * scale,
        colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
    ));
    addOriginBadges(*titleRow, resolution, scale);
    titleRow->addChild(ui::spacer());
    if (canReset) {
      titleRow->addChild(ui::button({
          .text = "Reset",
          .fontSize = Style::fontSizeMini * scale,
          .variant = ButtonVariant::Ghost,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick =
              [this, clearNotice, path = option.path]() {
                (void)m_store.remove(path);
                clearNotice();
                requestRebuild();
              },
      }));
    }

    schema_form::Context context{
        .option = option,
        .value = resolution.hasValue ? &resolution.value : nullptr,
        .hasValue = resolution.hasValue,
        .managed = m_store.contains(option.path),
        .enabled = controlsEnabled,
        .scale = scale,
        .unit = meta.unit,
        .defaultLabel = "Default",
        .placeholder = isAction ? std::string("e.g. overview-open or spawn kitty") : std::string{},
        .stage = [stageValue, path = option.path](const nlohmann::json& value) {
          stageValue(path, value);
        },
        .clear =
            [this, clearNotice, path = option.path]() {
              (void)m_store.remove(path);
              clearNotice();
              requestRebuild();
            },
    };
    auto control = schema_form::buildControl(context);
    const bool inlineBool = isInlineBoolOption(option);
    if (inlineBool) {
      titleRow->addChild(std::move(control));
    }
    row->addChild(std::move(titleRow));

    std::string caption = option.path + "  ·  " + std::string(schema::kindName(option.kind));
    if (option.min.has_value() && option.max.has_value()) {
      caption += "  ·  range " + formatNumber(*option.min) + ".." + formatNumber(*option.max);
    }
    if (option.hasDefault) {
      caption += "  ·  default " + option.defaultValue.dump();
    }
    if (!option.format.empty()) {
      caption += "  ·  format " + option.format;
    }
    row->addChild(makeLabel(
        caption, Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    if (!meta.description.empty()) {
      row->addChild(makeLabel(
          meta.description, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
    }
    if (option.path.ends_with(".action")) {
      row->addChild(makeLabel(
          "Examples: overview-open, window-close, or spawn kitty",
          Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
    }

    if (!inlineBool) {
      control->setFlexGrow(1.0F);
      auto controlRow = ui::row({
          .align = FlexAlign::Center,
          .gap = Style::spaceSm * scale,
          .fillWidth = true,
      });
      controlRow->addChild(std::move(control));
      row->addChild(std::move(controlRow));
    }

    body.addChild(std::move(row));
    body.addChild(ui::separator({}));
  };

  struct Corner {
    const char* title;
    const char* prefix;
    const char* id;
  };
  static constexpr std::array<Corner, 4> kCorners{{
      {.title = "Top left", .prefix = "hot_corners.top_left.", .id = "top-left"},
      {.title = "Top right", .prefix = "hot_corners.top_right.", .id = "top-right"},
      {.title = "Bottom left", .prefix = "hot_corners.bottom_left.", .id = "bottom-left"},
      {.title = "Bottom right", .prefix = "hot_corners.bottom_right.", .id = "bottom-right"},
  }};

  const std::string query = m_searchQuery;
  const bool searching = !query.empty();
  std::unordered_set<std::string>& expanded = m_pageExpandedSections[Page::HotCorners];
  const auto matches = [&](const schema::Option& option, std::string_view cornerTitle) {
    if (query.empty()) {
      return true;
    }
    const schema_meta::FieldMeta meta = schema_meta::fieldMeta(option.path);
    return StringUtils::containsInsensitive(cornerTitle, query)
        || StringUtils::containsInsensitive(meta.label, query)
        || StringUtils::containsInsensitive(option.path, query)
        || StringUtils::containsInsensitive(meta.description, query);
  };

  std::size_t visibleRows = 0;
  for (const Corner& corner : kCorners) {
    std::vector<const schema::Option*> rows;
    for (const char* suffix : {"enabled", "delay_ms", "action"}) {
      const std::string path = std::string(corner.prefix) + suffix;
      if (const schema::Option* option = m_schema.find(path); option != nullptr && matches(*option, corner.title)) {
        rows.push_back(option);
      }
    }
    if (rows.empty()) {
      continue;
    }
    const std::string key = std::string("corner-") + corner.id;
    Flex* card = addPageSection(*page, nullptr, corner.title, key, expanded, scale, !searching);
    for (const schema::Option* option : rows) {
      addRow(*card, *option);
      ++visibleRows;
    }
  }

  if (visibleRows == 0 && m_schemaError.empty()) {
    Flex* empty = addSection(*page, "No hot corner settings", scale);
    empty->addChild(makeLabel(
        query.empty() ? "No hot corner settings were found in the Umbriel schema."
                      : "No hot corner settings match \"" + query + "\".",
        Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
  }

  Flex* integration = addSection(*page, "Apply", scale);
  addStatusRow(*integration, "Unapplied edits", hasPendingChanges() ? "Yes" : "No", scale);
  integration->addChild(makeLabel(
      "Reset Page removes all managed hot_corners.* keys. Other sections and theme colors are untouched.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  auto actions = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  actions->addChild(ui::button({
      .text = "Reset Page",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = !m_schema.options.empty() && m_store.loaded(),
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { resetHotCornersPage(); },
  }));
  actions->addChild(ui::spacer());
  actions->addChild(ui::button({
      .text = "Discard",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges(),
      .variant = ButtonVariant::Ghost,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { discardChanges(); },
  }));
  actions->addChild(ui::button({
      .text = "Apply",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges() && m_store.loaded(),
      .variant = ButtonVariant::Primary,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceMd * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { applyChanges(); },
  }));
  integration->addChild(std::move(actions));

  (void)renderer;
  return page;
}

std::unique_ptr<Node> SettingsWindow::buildAutostartPage(Renderer& renderer, float scale) {
  auto page = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceMd * scale,
  });

  addGeneralNotice(*page, scale);

  page->addChild(buildPageHero(
      "rocket", "Autostart",
      "Commands run once when Umbriel starts. The managed list replaces the inherited list rather than "
      "appending to it; the first edit creates a managed copy. Changes take effect on the next startup "
      "or restart.",
      scale
  ));

  std::vector<std::string> effectiveItems;
  bool effectivePresent = false;
  if (m_autostartError.empty()) {
    const auto found = m_autostartSnapshot.values.find("general.autostart");
    if (found != m_autostartSnapshot.values.end() && found->second.is_array()) {
      effectivePresent = true;
      for (const nlohmann::json& item : found->second) {
        if (item.is_string()) {
          effectiveItems.push_back(item.get<std::string>());
        }
      }
    }
  }

  const bool managedPresent = m_store.contains("general.autostart");
  std::vector<std::string> managedItems;
  if (managedPresent) {
    if (const toml::node* node = m_store.get("general.autostart"); node != nullptr) {
      const nlohmann::json value = schema_values::tomlToJson(*node);
      if (value.is_array()) {
        for (const nlohmann::json& item : value) {
          if (item.is_string()) {
            managedItems.push_back(item.get<std::string>());
          }
        }
      }
    }
  }
  std::vector<std::string> displayItems = managedPresent ? managedItems : effectiveItems;

  const auto toJsonArray = [](const std::vector<std::string>& items) {
    nlohmann::json array = nlohmann::json::array();
    for (const std::string& item : items) {
      array.push_back(item);
    }
    return array;
  };
  const nlohmann::json managedJson = toJsonArray(managedItems);
  const nlohmann::json effectiveJson = toJsonArray(effectiveItems);
  const bool savedShadowed = m_autostartBaseline.has_value() && effectivePresent
      && *m_autostartBaseline != effectiveJson;
  const bool staged = managedPresent
      && (!m_autostartBaseline.has_value() || managedJson != *m_autostartBaseline);

  std::string source = "Unset";
  if (savedShadowed) {
    source = managedPresent ? "Not active" : "Pending reset";
  } else if (managedPresent) {
    source = "Managed";
  } else if (m_autostartBaseline.has_value()) {
    source = "Pending reset";
  } else if (!m_autostartError.empty()) {
    source = "Unavailable";
  } else if (effectivePresent && !effectiveItems.empty()) {
    source = "Inherited";
  } else if (effectivePresent) {
    source = "Default";
  }
  const std::string effectiveCount =
      m_autostartError.empty() ? std::to_string(effectiveItems.size()) : std::string("Unavailable");

  Flex* status = addSection(*page, "Status", scale);
  addStatusRow(*status, "Effective commands", effectiveCount, scale);
  addStatusRow(*status, "Source", source, scale);
  addStatusRow(
      *status, "Managed override",
      managedPresent && savedShadowed ? "Yes · not active"
          : managedPresent             ? "Yes · replaces inherited"
                                       : "No",
      scale
  );
  addStatusRow(*status, "Displayed commands", std::to_string(displayItems.size()), scale);
  auto statusActions = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  statusActions->addChild(ui::spacer());
  statusActions->addChild(ui::button({
      .text = "Refresh",
      .fontSize = Style::fontSizeCaption * scale,
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() {
        loadSchema();
        refreshAutostart();
        requestRebuild();
      },
  }));
  status->addChild(std::move(statusActions));
  status->addChild(makeLabel(
      "Restart required: commands run at startup, so applied changes appear on the next Umbriel startup.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  if (!m_autostartError.empty()) {
    auto notice = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * scale,
        .padding = Style::spaceMd * scale,
        .fill = colorSpecFromRole(ColorRole::ErrorContainer, 0.55F),
        .radius = Style::scaledRadiusMd(scale),
        .border = colorSpecFromRole(ColorRole::Error, 0.55F),
        .borderWidth = Style::borderWidth,
    });
    notice->addChild(makeLabel(
        "Autostart configuration unavailable", Style::fontSizeBody * scale,
        colorSpecFromRole(ColorRole::OnErrorContainer), FontWeight::Bold
    ));
    notice->addChild(makeLabel(
        m_autostartError, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnErrorContainer)
    ));
    page->addChild(std::move(notice));
  }

  Flex* card = addSection(*page, "Startup commands", scale);
  auto sourceRow = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  const std::string sourceTitle = source == "Managed" ? "Managed list"
      : source == "Not active"                       ? "Managed list · not active"
      : source == "Pending reset"                    ? "Inherited list · pending reset"
      : source == "Inherited"                        ? "Inherited list"
      : source == "Default"                          ? "Default list"
      : source == "Unavailable"                      ? "Autostart unavailable"
                                                     : "No autostart list";
  sourceRow->addChild(makeLabel(
      sourceTitle, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
  ));
  if (source == "Managed") {
    sourceRow->addChild(makeBadge(
        "Managed", colorSpecFromRole(ColorRole::Primary, 0.16F), colorSpecFromRole(ColorRole::Primary), scale
    ));
  } else if (source == "Not active") {
    sourceRow->addChild(makeBadge(
        "Not active", colorSpecFromRole(ColorRole::ErrorContainer, 0.3F),
        colorSpecFromRole(ColorRole::Error), scale
    ));
  } else if (source == "Pending reset") {
    sourceRow->addChild(makeBadge(
        "Pending reset", colorSpecFromRole(ColorRole::Secondary, 0.16F),
        colorSpecFromRole(ColorRole::Secondary), scale
    ));
  } else {
    sourceRow->addChild(makeBadge(
        source, colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.55F),
        colorSpecFromRole(ColorRole::OnSurfaceVariant), scale
    ));
  }
  if (staged) {
    sourceRow->addChild(makeBadge(
        "Staged", colorSpecFromRole(ColorRole::Secondary, 0.16F),
        colorSpecFromRole(ColorRole::Secondary), scale
    ));
  }
  card->addChild(std::move(sourceRow));
  if (source == "Not active") {
    card->addChild(makeLabel(
        "config.toml or a later include also defines general.autostart, so this managed list is ignored. "
        "Edit the owning file or remove the base list to make this override active.",
        Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Error)
    ));
  }
  card->addChild(makeLabel(
      "The managed array replaces the inherited list. Adding, removing, or reordering here stages a "
      "managed copy; Reset Page returns to the inherited list.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  if (!m_store.loaded()) {
    card->addChild(makeLabel(
        "The managed settings file is not loaded; autostart editing is disabled.",
        Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::Error)
    ));
  } else if (!managedPresent && !m_autostartError.empty()) {
    card->addChild(makeLabel(
        "The effective autostart list is unavailable. Refresh before creating a managed replacement.",
        Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::Error)
    ));
  } else {
    auto editor = std::make_unique<ListEditor>();
    editor->setScale(scale);
    editor->setAddPlaceholder("Command, e.g. noctalia");
    editor->setDragTooltip("Reorder");
    ListEditor* editorPtr = editor.get();
    (void)wireListEditor(
        *editorPtr, displayItems,
        [this](const std::vector<std::string>& items) {
          if (!m_store.loaded()) {
            return;
          }
          m_store.setStringArray("general.autostart", items);
          m_applyNotice.clear();
          m_applyNoticeError = false;
          requestRebuild();
        }
    );
    card->addChild(std::move(editor));
  }
  card->addChild(makeLabel(
      "Commands are plain shell command lines. A managed empty list suppresses the inherited autostart list.",
      Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  Flex* integration = addSection(*page, "Apply", scale);
  addStatusRow(*integration, "Unapplied edits", hasPendingChanges() ? "Yes" : "No", scale);
  integration->addChild(makeLabel(
      "Reset Page removes the managed general.autostart array. The inherited list returns after Apply and "
      "the next startup.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  auto actions = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  actions->addChild(ui::button({
      .text = "Reset Page",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = m_store.loaded(),
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { resetAutostartPage(); },
  }));
  actions->addChild(ui::spacer());
  actions->addChild(ui::button({
      .text = "Discard",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges(),
      .variant = ButtonVariant::Ghost,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { discardChanges(); },
  }));
  actions->addChild(ui::button({
      .text = "Apply",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges() && m_store.loaded(),
      .variant = ButtonVariant::Primary,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceMd * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { applyChanges(); },
  }));
  integration->addChild(std::move(actions));

  (void)renderer;
  return page;
}

std::unique_ptr<Node> SettingsWindow::buildKeybindsPage(Renderer& renderer, float scale) {
  auto page = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceMd * scale,
  });

  addGeneralNotice(*page, scale);
  addKeybindNotice(*page, scale);

  page->addChild(buildPageHero(
      "keyboard", "Keybinds",
      "Every active binding, read from `umbriel config get keybinds --json` — the merged result of "
      "config.toml and every include. Managed overrides are written to umbriel-settings.toml.",
      scale
  ));

  const bool searching = !m_searchQuery.empty();
  std::vector<const keybinds::Binding*> managedBindings;
  managedBindings.reserve(m_keybinds.bindings.size());
  std::vector<std::string> groups;
  for (const keybinds::Binding& binding : m_keybinds.bindings) {
    if (m_keybindManagedOnly && !binding.managed) {
      continue;
    }
    managedBindings.push_back(&binding);
    if (groups.empty() || groups.back() != binding.group) {
      groups.push_back(binding.group);
    }
  }

  std::vector<TabDefinition> tabs{{.id = "all", .label = "All"}};
  std::vector<std::string> pillIds{"all"};
  for (const std::string& group : groups) {
    tabs.push_back({.id = group, .label = group});
    pillIds.push_back(group);
  }
  const std::size_t pillIndex = selectedTabIndex(Page::Keybinds, pillIds);
  const std::string selectedTab = pillIds[pillIndex];
  const auto storedTab = m_pageTabs.find(Page::Keybinds);
  if (storedTab == m_pageTabs.end()
      || std::ranges::find(pillIds, storedTab->second) == pillIds.end()) {
    m_pageTabs[Page::Keybinds] = "all";
  }

  std::vector<const keybinds::Binding*> visibleBindings;
  visibleBindings.reserve(managedBindings.size());
  for (const keybinds::Binding* bindingPtr : managedBindings) {
    const keybinds::Binding& binding = *bindingPtr;
    if (!searching && selectedTab != "all" && binding.group != selectedTab) {
      continue;
    }
    if (searching) {
      const std::string title = keybinds::actionTitle(binding);
      const bool matches = StringUtils::containsInsensitive(binding.chord, m_searchQuery)
          || StringUtils::containsInsensitive(binding.action, m_searchQuery)
          || StringUtils::containsInsensitive(title, m_searchQuery)
          || StringUtils::containsInsensitive(binding.description, m_searchQuery)
          || StringUtils::containsInsensitive(binding.group, m_searchQuery)
          || (binding.release.has_value() && StringUtils::containsInsensitive(*binding.release, m_searchQuery));
      if (!matches) {
        continue;
      }
    }
    visibleBindings.push_back(&binding);
  }

  Flex* summary = addSection(*page, "Summary", scale);
  addStatusRow(*summary, "Active bindings", std::to_string(m_keybinds.bindings.size()), scale);
  addStatusRow(*summary, "Managed overrides", std::to_string(m_keybinds.managedCount), scale);
  if (m_keybinds.inactiveCount > 0) {
    addStatusRow(*summary, "Inactive overrides", std::to_string(m_keybinds.inactiveCount), scale);
  }
  if (searching || m_keybindManagedOnly || selectedTab != "all") {
    addStatusRow(
        *summary, "Showing",
        std::to_string(visibleBindings.size()) + " of " + std::to_string(m_keybinds.bindings.size()), scale
    );
  }
  addStatusRow(*summary, "Source", "umbriel config get keybinds --json", scale, true);
  summary->addChild(makeLabel(
      "Inherited bindings are read-only in the app; changing one requires editing the file that owns it. "
      "Managed bindings only take effect for chords that config.toml and later includes do not define.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  Flex* add = addSection(*page, "Add a keybind", scale);
  auto addRow = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  addRow->addChild(ui::keybindRecorder({
      .chord = m_newKeybindChord,
      .scale = scale,
      .unsetPlaceholder = "Record chord",
      .recordingPlaceholder = "Press keys…",
      .modifierPolicy = ModifierPolicy::Optional,
      .allowSuper = true,
      .escapeCancels = true,
      .width = 190.0F * scale,
      .onCommit = [this](KeyChord chord) { m_newKeybindChord = chord; },
      .onRecordingChanged = [this](bool recording) { setKeybindRecording(recording); },
      .onReject = [this](KeybindRejection reason) {
        m_keybindNotice = reason == KeybindRejection::Modifier
            ? "That chord uses a modifier the recorder cannot capture here."
            : "That chord cannot be used as a global keybind.";
        m_keybindNoticeError = true;
        requestRebuild();
      },
  }));
  addRow->addChild(ui::input({
      .out = &m_keybindActionInput,
      .value = m_newKeybindAction,
      .placeholder = "Action or command, e.g. window-close or spawn kitty",
      .fontSize = Style::fontSizeBody * scale,
      .controlHeight = Style::controlHeight * scale,
      .horizontalPadding = Style::spaceSm * scale,
      .clearButtonEnabled = true,
      .height = Style::controlHeight * scale,
      .flexGrow = 1.0F,
      .onChange = [this](const std::string& value) { m_newKeybindAction = value; },
  }));
  addRow->addChild(ui::button({
      .text = "Add",
      .fontSize = Style::fontSizeCaption * scale,
      .variant = ButtonVariant::Primary,
      .minHeight = Style::controlHeight * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceMd * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { addKeybind(); },
  }));
  add->addChild(std::move(addRow));
  add->addChild(makeLabel(
      "The chord is captured with a keyboard-shortcuts inhibitor, so chords already owned by Umbriel can be "
      "recorded here. Mouse and wheel binds remain read-only for now.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  if (!searching && !groups.empty()) {
    page->addChild(buildPillRow(tabs, selectedTab, scale, [this](std::string id) {
      selectTab(Page::Keybinds, std::move(id));
    }));
  }

  const auto addFooter = [&]() {
    Flex* integration = addSection(*page, "Apply", scale);
    addStatusRow(*integration, "Unapplied edits", hasPendingChanges() ? "Yes" : "No", scale);
    integration->addChild(makeLabel(
        "Apply writes staged keybind changes to umbriel-settings.toml and reloads Umbriel. Discard drops "
        "pending keybind edits.",
        Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    auto actions = ui::row({
        .align = FlexAlign::Center,
        .gap = Style::spaceSm * scale,
        .fillWidth = true,
    });
    actions->addChild(ui::spacer());
    actions->addChild(ui::button({
        .text = "Discard",
        .fontSize = Style::fontSizeCaption * scale,
        .enabled = hasPendingChanges(),
        .variant = ButtonVariant::Ghost,
        .minHeight = Style::controlHeightSm * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceSm * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = [this]() { discardChanges(); },
    }));
    actions->addChild(ui::button({
        .text = "Apply",
        .fontSize = Style::fontSizeCaption * scale,
        .enabled = hasPendingChanges() && m_store.loaded(),
        .variant = ButtonVariant::Primary,
        .minHeight = Style::controlHeightSm * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceMd * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = [this]() { applyChanges(); },
    }));
    integration->addChild(std::move(actions));
  };

  if (m_keybinds.bindings.empty()) {
    Flex* empty = addSection(*page, "No bindings", scale);
    empty->addChild(makeLabel(
        m_keybinds.error.empty() ? "No keybinds were returned by Umbriel." : m_keybinds.error,
        Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    addFooter();
    return page;
  }

  if (visibleBindings.empty()) {
    Flex* empty = addSection(*page, searching ? "No matches" : "No keybinds", scale);
    std::string message;
    if (searching) {
      message = "No keybinds match \"" + m_searchQuery + "\".";
    } else if (selectedTab != "all") {
      message = "No keybinds in " + selectedTab + ".";
    } else if (m_keybindManagedOnly) {
      message = "No managed keybinds yet. Add a new managed binding above, then press Apply.";
    } else {
      message = "No keybinds to show.";
    }
    empty->addChild(makeLabel(message, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)));
    addFooter();
    return page;
  }

  std::string currentGroup;
  Flex* groupBody = nullptr;
  for (const keybinds::Binding* bindingPtr : visibleBindings) {
    const keybinds::Binding& binding = *bindingPtr;
    if (binding.group != currentGroup) {
      currentGroup = binding.group;
      groupBody = addSection(*page, currentGroup, scale);
    }
    if (groupBody == nullptr) {
      continue;
    }
    const bool shadowed = binding.managed && binding.actionShadowed;

    auto row = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * scale,
    });
    auto top = ui::row({
        .align = FlexAlign::Center,
        .justify = FlexJustify::Start,
        .gap = Style::spaceSm * scale,
        .fillWidth = true,
    });

    auto text = ui::column({
        .align = FlexAlign::Stretch,
        .gap = 1.0F * scale,
        .flexGrow = 1.0F,
    });
    auto titleRow = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * scale,
    });
    titleRow->addChild(makeLabel(
        keybinds::actionTitle(binding), Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurface),
        FontWeight::Bold
    ));
    if (shadowed) {
      titleRow->addChild(makeBadge(
          "Not active", colorSpecFromRole(ColorRole::ErrorContainer, 0.3F),
          colorSpecFromRole(ColorRole::Error), scale
      ));
    } else {
      titleRow->addChild(makeBadge(
          binding.managed ? "Override" : "Inherited",
          binding.managed ? colorSpecFromRole(ColorRole::Primary, 0.16F)
                          : colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.65F),
          binding.managed ? colorSpecFromRole(ColorRole::Primary) : colorSpecFromRole(ColorRole::OnSurfaceVariant),
          scale
      ));
    }
    if (!binding.keyboardEditable) {
      titleRow->addChild(makeBadge(
          "Read-only", colorSpecFromRole(ColorRole::Secondary, 0.14F), colorSpecFromRole(ColorRole::Secondary), scale
      ));
    }
    text->addChild(std::move(titleRow));

    std::string detail = binding.action;
    if (binding.hasRelease()) {
      detail += "  ·  release: " + *binding.release;
    }
    if (!binding.repeat) {
      detail += "  ·  no repeat";
    }
    if (binding.allowWhenLocked) {
      detail += "  ·  when locked";
    }
    if (binding.allowWhenInhibited) {
      detail += "  ·  when inhibited";
    }
    if (binding.cooldownMs.has_value()) {
      detail += "  ·  cooldown " + std::to_string(*binding.cooldownMs) + " ms";
    }
    if (!detail.empty()) {
      text->addChild(makeLabel(
          detail, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
    }
    if (shadowed) {
      text->addChild(makeLabel(
          binding.activeAction.empty()
              ? "Umbriel is using the inherited action. This chord is also defined in config.toml or a later include."
              : "Umbriel is using \"" + binding.activeAction
                    + "\". This chord is also defined in config.toml or a later include.",
          Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Error)
      ));
    }
    top->addChild(std::move(text));

    if (binding.managed && binding.keyboardEditable) {
      const std::optional<KeyChord> chord = keybinds::parseChord(binding.chord, m_keybindModKey);
      top->addChild(ui::keybindRecorder({
          .chord = chord,
          .scale = scale,
          .unsetPlaceholder = "Rebind",
          .recordingPlaceholder = "Press keys…",
          .modifierPolicy = ModifierPolicy::Optional,
          .allowSuper = true,
          .escapeCancels = true,
          .width = 180.0F * scale,
          .onCommit =
              [this, binding](KeyChord value) {
                commitKeybindChord(binding, keybinds::formatChord(value, m_keybindModKey));
              },
          .onRecordingChanged = [this](bool recording) { setKeybindRecording(recording); },
          .onReject = [this](KeybindRejection) {
            m_keybindNotice = "That chord cannot be captured as a global keybind.";
            m_keybindNoticeError = true;
            requestRebuild();
          },
      }));
    } else {
      top->addChild(makeBadge(
          binding.chord, colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.7F),
          colorSpecFromRole(ColorRole::OnSurface), scale
      ));
    }

    if (binding.managed && !shadowed) {
      top->addChild(ui::button({
          .text = "Edit",
          .fontSize = Style::fontSizeMini * scale,
          .variant = ButtonVariant::Ghost,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick =
              [this, chord = binding.chord, action = binding.action]() {
                m_editingKeybindChord = chord;
                m_editingKeybindAction = action;
                requestRebuild();
              },
      }));
    }
    if (binding.managed) {
      top->addChild(ui::button({
          .glyph = "trash",
          .fontSize = Style::fontSizeMini * scale,
          .glyphSize = Style::fontSizeBody * scale,
          .variant = ButtonVariant::Ghost,
          .tooltip = "Remove managed override",
          .minWidth = Style::controlHeightSm * scale,
          .minHeight = Style::controlHeightSm * scale,
          .padding = Style::spaceXs * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick = [this, chord = binding.chord]() { deleteKeybind(chord); },
      }));
    }
    row->addChild(std::move(top));

    if (binding.managed && !shadowed && m_editingKeybindChord == binding.chord) {
      auto editRow = ui::row({
          .align = FlexAlign::Center,
          .gap = Style::spaceXs * scale,
          .fillWidth = true,
      });
      editRow->addChild(ui::input({
          .out = &m_keybindEditInput,
          .value = m_editingKeybindAction,
          .placeholder = "Action or command",
          .fontSize = Style::fontSizeCaption * scale,
          .controlHeight = Style::controlHeightSm * scale,
          .horizontalPadding = Style::spaceSm * scale,
          .clearButtonEnabled = true,
          .height = Style::controlHeightSm * scale,
          .flexGrow = 1.0F,
          .onChange = [this](const std::string& value) { m_editingKeybindAction = value; },
      }));
      editRow->addChild(ui::button({
          .text = "Save",
          .fontSize = Style::fontSizeMini * scale,
          .variant = ButtonVariant::Primary,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick =
              [this, chord = binding.chord]() {
                const std::string value =
                    m_keybindEditInput != nullptr ? m_keybindEditInput->value() : m_editingKeybindAction;
                commitKeybindAction(chord, value);
              },
      }));
      editRow->addChild(ui::button({
          .text = "Cancel",
          .fontSize = Style::fontSizeMini * scale,
          .variant = ButtonVariant::Ghost,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick =
              [this]() {
                m_editingKeybindChord.clear();
                m_editingKeybindAction.clear();
                requestRebuild();
              },
      }));
      row->addChild(std::move(editRow));
    }

    groupBody->addChild(std::move(row));
    groupBody->addChild(ui::separator({}));
  }

  addFooter();
  (void)renderer;
  return page;
}

std::unique_ptr<Node> SettingsWindow::buildIconsPage(Renderer& renderer, float scale) {
  auto page = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceMd * scale,
  });

  addGeneralNotice(*page, scale);

  page->addChild(buildPageHero(
      "apps", "Icons",
      "Icon themes are read from the XDG icon directories. Noctalia follows GSettings and GTK, while Qt and "
      "KDE configuration is kept in sync only when those environments are detected.",
      scale
  ));

  const icons::EffectiveTheme effective = icons::effectiveTheme(m_iconThemes);
  const std::vector<icons::Target> detectedTargets = icons::targets();
  const auto knownTheme = [this](std::string_view id) {
    return std::ranges::any_of(m_iconThemes, [id](const icon_theme::Theme& theme) { return theme.id == id; });
  };
  const std::string query = m_searchQuery;
  const auto matches = [&query](std::string_view id, std::string_view name) {
    return query.empty() || StringUtils::containsInsensitive(id, query)
        || StringUtils::containsInsensitive(name, query);
  };

  Flex* status = addSection(*page, "Status", scale);
  addStatusRow(
      *status, "Effective theme", effective.theme.empty() ? "System default" : effective.theme, scale
  );
  addStatusRow(*status, "Source", effective.source, scale);
  addStatusRow(*status, "Themes found", std::to_string(m_iconThemes.size()), scale);
  addStatusRow(*status, "Catalog", m_iconThemesLoaded ? "Loaded" : "Not scanned", scale);
  if (!m_iconsError.empty()) {
    addStatusRow(*status, "Scan", m_iconsError, scale, true);
  }
  for (const icons::Target& target : detectedTargets) {
    addStatusRow(
        *status, target.label, target.path.string() + (target.exists ? "" : "  (will create)"), scale, true
    );
  }
  status->addChild(makeLabel(
      "Noctalia uses the GTK/GSettings icon theme. Qt and KDE files are updated only when their configuration "
      "or platform integration is present.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  auto rescanRow = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  rescanRow->addChild(ui::spacer());
  rescanRow->addChild(ui::button({
      .text = "Rescan themes",
      .fontSize = Style::fontSizeCaption * scale,
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { reloadIconThemes(); requestRebuild(); },
  }));
  status->addChild(std::move(rescanRow));

  Flex* themesSection = addSection(*page, "Icon themes", scale);
  themesSection->addChild(makeLabel(
      "Selecting a theme writes GTK settings, detected Qt/KDE targets, and the GSettings icon-theme override.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  auto defaultRow = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .paddingV = Style::spaceXs * scale,
      .fillWidth = true,
  });
  defaultRow->addChild(ui::radioButton({
      .checked = m_icons.resetRequested || (m_icons.theme.empty() && m_icons.loadedTheme.empty()),
      .scale = scale,
      .onChange =
          [this](bool checked) {
            if (!checked) {
              return;
            }
            m_icons.reset();
            m_applyNotice.clear();
            m_applyNoticeError = false;
            requestRebuild();
          },
  }));
  auto defaultText = ui::column({
      .align = FlexAlign::Stretch,
      .gap = 1.0F * scale,
      .flexGrow = 1.0F,
  });
  defaultText->addChild(makeLabel(
      "System default", Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
  ));
  defaultText->addChild(makeLabel(
      "Remove managed icon keys and reset the GSettings override.", Style::fontSizeCaption * scale,
      colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  defaultRow->addChild(std::move(defaultText));
  themesSection->addChild(std::move(defaultRow));
  themesSection->addChild(ui::separator({}));

  const auto addThemeRow = [&](const icon_theme::Theme* theme, std::string_view id, std::string_view name,
                               bool missing) {
    auto row = ui::row({
        .align = FlexAlign::Center,
        .gap = Style::spaceSm * scale,
        .paddingV = Style::spaceXs * scale,
        .fillWidth = true,
    });
    const bool current = !missing && id == effective.theme;
    const bool hidden = theme != nullptr && theme->hidden;
    row->addChild(ui::radioButton({
        .checked = !m_icons.resetRequested && m_icons.theme == id,
        .enabled = !missing,
        .scale = scale,
        .onChange =
            [this, id = std::string(id), missing](bool checked) {
              if (!checked || missing) {
                return;
              }
              m_icons.theme = id;
              m_icons.resetRequested = false;
              m_applyNotice.clear();
              m_applyNoticeError = false;
              requestRebuild();
            },
    }));

    auto preview = ui::row({
        .align = FlexAlign::Center,
        .gap = 2.0F * scale,
    });
    struct PreviewIcon {
      std::string_view names[4];
      std::string_view glyph;
    };
    static constexpr PreviewIcon kPreviewIcons[] = {
        {{"folder", "folder-activities", "folder-applications", "desktop"}, "folder"},
        {{"user-home", "go-home", "home", "desktop"}, "home"},
        {{"text-x-generic", "text-plain", "document-multiple", "document-new"}, "file-text"},
        {{"image-x-generic", "image", "photo", "favorites"}, "photo"},
    };
    const icon_theme::Theme* ownTheme = nullptr;
    if (!missing) {
      const auto found = std::ranges::find_if(m_iconThemes, [id](const icon_theme::Theme& theme) {
        return theme.id == id;
      });
      if (found != m_iconThemes.end()) {
        ownTheme = &*found;
      }
    }
    for (const PreviewIcon& icon : kPreviewIcons) {
      std::optional<std::filesystem::path> path;
      if (ownTheme != nullptr) {
        for (const std::string_view candidateName : icon.names) {
          path = icon_theme::findIconInTheme(*ownTheme, candidateName, 24, 1);
          if (path.has_value()) {
            break;
          }
        }
      }
      if (!path.has_value() && !missing) {
        path = icon_theme::findIcon(m_iconThemes, id, icon.names[0], 24, 1);
      }
      if (path.has_value()) {
        preview->addChild(ui::image({
            .fit = ImageFit::Contain,
            .width = 24.0F * scale,
            .height = 24.0F * scale,
            .configure =
                [&renderer, path = *path, scale](Image& image) {
                  image.setSourceFile(
                      renderer, path.string(),
                      {.targetSize = static_cast<int>(48.0F * scale), .mipmap = true}
                  );
                },
        }));
      } else {
        preview->addChild(ui::glyph({
            .glyph = std::string(icon.glyph),
            .glyphSize = 16.0F * scale,
            .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
        }));
      }
    }
    row->addChild(std::move(preview));

    auto text = ui::column({
        .align = FlexAlign::Stretch,
        .gap = 1.0F * scale,
        .flexGrow = 1.0F,
    });
    auto titleRow = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * scale,
    });
    titleRow->addChild(makeLabel(
        name.empty() ? id : name, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurface),
        FontWeight::Bold
    ));
    if (current) {
      titleRow->addChild(makeBadge(
          "Current", colorSpecFromRole(ColorRole::Primary, 0.16F), colorSpecFromRole(ColorRole::Primary), scale
      ));
    }
    if (missing) {
      titleRow->addChild(makeBadge(
          "Missing", colorSpecFromRole(ColorRole::ErrorContainer, 0.3F), colorSpecFromRole(ColorRole::Error), scale
      ));
    }
    if (hidden) {
      titleRow->addChild(makeBadge(
          "Hidden", colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.65F),
          colorSpecFromRole(ColorRole::OnSurfaceVariant), scale
      ));
    }
    text->addChild(std::move(titleRow));
    text->addChild(makeLabel(id, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)));
    if (theme != nullptr && !theme->comment.empty()) {
      text->addChild(makeLabel(
          theme->comment, Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
    }
    row->addChild(std::move(text));
    themesSection->addChild(std::move(row));
    themesSection->addChild(ui::separator({}));
  };

  const std::string missingTheme =
      !m_icons.theme.empty() && !knownTheme(m_icons.theme) ? m_icons.theme : std::string{};
  const bool missingShown = !missingTheme.empty() && matches(missingTheme, missingTheme);
  if (missingShown) {
    addThemeRow(nullptr, missingTheme, missingTheme, true);
  }

  std::vector<const icon_theme::Theme*> visibleThemes;
  visibleThemes.reserve(m_iconThemes.size());
  for (const icon_theme::Theme& theme : m_iconThemes) {
    if (theme.hidden && theme.id != effective.theme && theme.id != m_icons.theme) {
      continue;
    }
    if (!matches(theme.id, theme.name.empty() ? theme.id : theme.name)) {
      continue;
    }
    visibleThemes.push_back(&theme);
  }
  std::ranges::sort(visibleThemes, [&effective](const icon_theme::Theme* lhs, const icon_theme::Theme* rhs) {
    const bool lhsCurrent = lhs->id == effective.theme;
    const bool rhsCurrent = rhs->id == effective.theme;
    if (lhsCurrent != rhsCurrent) {
      return lhsCurrent;
    }
    const std::string lhsName = StringUtils::toLower(lhs->name.empty() ? lhs->id : lhs->name);
    const std::string rhsName = StringUtils::toLower(rhs->name.empty() ? rhs->id : rhs->name);
    if (lhsName != rhsName) {
      return lhsName < rhsName;
    }
    return lhs->id < rhs->id;
  });
  for (const icon_theme::Theme* theme : visibleThemes) {
    addThemeRow(theme, theme->id, theme->name.empty() ? theme->id : theme->name, false);
  }

  if (visibleThemes.empty() && !missingShown) {
    Flex* empty = addSection(*page, "No icon themes", scale);
    const std::string emptyMessage = !query.empty()
        ? "No icon themes match \"" + query + "\"."
        : (m_iconThemes.empty() ? (m_iconsError.empty() ? "No icon themes were found." : m_iconsError)
                                : "No visible icon themes.");
    empty->addChild(makeLabel(
        emptyMessage, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    empty->addChild(makeLabel(
        "Searched paths:", Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    for (const std::filesystem::path& directory : xdg::iconBaseDirs()) {
      empty->addChild(makeLabel(
          "  " + directory.string(), Style::fontSizeCaption * scale,
          colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
    }
    auto actions = ui::row({
        .align = FlexAlign::Center,
        .gap = Style::spaceSm * scale,
        .fillWidth = true,
    });
    actions->addChild(ui::spacer());
    actions->addChild(ui::button({
        .text = "Rescan themes",
        .fontSize = Style::fontSizeCaption * scale,
        .variant = ButtonVariant::Outline,
        .minHeight = Style::controlHeightSm * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceSm * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = [this]() { reloadIconThemes(); requestRebuild(); },
    }));
    empty->addChild(std::move(actions));
  }

  Flex* integration = addSection(*page, "Apply", scale);
  addStatusRow(*integration, "Unapplied edits", hasPendingChanges() ? "Yes" : "No", scale);
  integration->addChild(makeLabel(
      "Reset Page stages removal of every managed icon key and a GSettings reset. Apply writes only the files "
      "that are detected or configured for this session.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  auto actions = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  actions->addChild(ui::button({
      .text = "Reset Page",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = true,
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { resetIconsPage(); },
  }));
  actions->addChild(ui::spacer());
  actions->addChild(ui::button({
      .text = "Discard",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges(),
      .variant = ButtonVariant::Ghost,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { discardChanges(); },
  }));
  actions->addChild(ui::button({
      .text = "Apply",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges() && m_store.loaded(),
      .variant = ButtonVariant::Primary,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceMd * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { applyChanges(); },
  }));
  integration->addChild(std::move(actions));

  (void)renderer;
  return page;
}

std::unique_ptr<Node> SettingsWindow::buildCursorsPage(Renderer& renderer, float scale) {
  auto page = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceMd * scale,
  });

  addGeneralNotice(*page, scale);

  page->addChild(buildPageHero(
      "mouse-2", "Cursors",
      "Umbriel owns the live cursor through [input.cursor]. GTK settings and GSettings are synced so desktop "
      "applications follow the same theme and size.",
      scale
  ));

  settings::Store savedCursorStore;
  bool savedCursorLoaded = false;
  if (!m_store.path().empty()) {
    savedCursorStore.setPath(m_store.path());
    savedCursorLoaded = savedCursorStore.load();
  }
  const cursors::Effective effective = cursors::effective(
      m_store, m_state, savedCursorLoaded ? &savedCursorStore : nullptr
  );
  const std::vector<cursors::Target> detectedTargets = cursors::targets();
  const bool gsettingsAvailable = gsettings::available("org.gnome.desktop.interface", "cursor-theme");
  const std::string query = m_searchQuery;
  const auto knownTheme = [this](std::string_view id) {
    return std::ranges::any_of(m_cursorThemes, [id](const cursor_theme::Theme& theme) { return theme.id == id; });
  };
  const auto matches = [&query](std::string_view id, std::string_view name) {
    return query.empty() || StringUtils::containsInsensitive(id, query)
        || StringUtils::containsInsensitive(name, query);
  };
  const bool systemDefaultSelected = m_cursorDraft.resetAll || m_cursorDraft.resetTheme
      || (m_cursorDraft.theme.empty() && m_cursorDraft.loadedTheme.empty());
  const auto systemDefaultLabel = [&]() {
    return m_cursorDraft.resetAll || m_cursorDraft.resetTheme || m_cursorDraft.theme.empty()
        ? std::string("System default")
        : m_cursorDraft.theme;
  };

  const auto makePreview = [&](std::string_view themeId, std::string_view name, float box,
                               int preferred) -> std::unique_ptr<Node> {
    const std::optional<std::filesystem::path> path = cursor_theme::findCursor(m_cursorThemes, themeId, name);
    if (path.has_value()) {
      if (const std::optional<cursor_theme::Image> image = cursor_theme::load(*path, preferred);
          image.has_value() && !image->rgba.empty() && image->width > 0 && image->height > 0) {
        return ui::image({
            .fit = ImageFit::Contain,
            .width = box,
            .height = box,
            .configure =
                [&renderer, data = image->rgba, width = image->width, height = image->height](Image& control) {
                  control.setSourceRaw(
                      renderer, data.data(), data.size(), width, height, width * 4, PixmapFormat::RGBA, true
                  );
                },
        });
      }
    }
    return ui::glyph({
        .glyph = "mouse",
        .glyphSize = box * 0.65F,
        .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
    });
  };

  const bool managedCursor = m_store.contains("input.cursor.theme")
      || m_store.contains("input.cursor.size");
  Flex* status = addSection(*page, "Status", scale);
  addStatusRow(*status, "Selected theme", systemDefaultLabel(), scale);
  addStatusRow(
      *status, "Live theme", effective.liveTheme.empty() ? "System default" : effective.liveTheme, scale
  );
  addStatusRow(*status, "Live theme source", effective.liveThemeSource, scale);
  addStatusRow(*status, "Selected size", std::to_string(m_cursorDraft.size) + " px", scale);
  addStatusRow(
      *status, "Live size", std::to_string(effective.liveSize) + " px  ·  " + effective.liveSizeSource,
      scale, true
  );
  addStatusRow(
      *status, "Managed override", managedCursor ? "Yes" : "No", scale
  );
  if (m_cursorDraft.size != m_cursorDraft.loadedSize) {
    addStatusRow(*status, "Size edit", "Staged", scale);
  }
  if (effective.themeShadowed) {
    addStatusRow(*status, "Theme override", "Not active — saved but the live value comes from elsewhere", scale, true);
  }
  if (effective.sizeShadowed) {
    addStatusRow(*status, "Size override", "Not active — saved but the live value comes from elsewhere", scale, true);
  }
  addStatusRow(*status, "Themes found", std::to_string(m_cursorThemes.size()), scale);
  addStatusRow(*status, "GSettings", gsettingsAvailable ? "Available" : "Unavailable", scale);
  addStatusRow(*status, "Catalog", m_cursorThemesLoaded ? "Loaded" : "Not scanned", scale);
  if (!m_cursorError.empty()) {
    addStatusRow(*status, "Scan", m_cursorError, scale, true);
  }
  for (const cursors::Target& target : detectedTargets) {
    addStatusRow(
        *status, target.label, target.path.string() + (target.exists ? "" : "  (will create)"), scale, true
    );
  }
  status->addChild(makeLabel(
      "Umbriel exports XCURSOR_THEME and XCURSOR_SIZE at startup. Already-running Qt/X11/libXcursor "
      "applications may keep the old environment until Umbriel restarts.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  if (effective.themeShadowed || effective.sizeShadowed) {
    auto warning = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * scale,
        .padding = Style::spaceMd * scale,
        .fill = colorSpecFromRole(ColorRole::ErrorContainer, 0.45F),
        .radius = Style::scaledRadiusMd(scale),
        .border = colorSpecFromRole(ColorRole::Error, 0.45F),
        .borderWidth = Style::borderWidth,
    });
    warning->addChild(makeLabel(
        "Managed cursor values are saved but not active",
        Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnErrorContainer), FontWeight::Bold
    ));
    warning->addChild(makeLabel(
        "The base configuration or the file that owns the live cursor sets a different value. Edit that "
        "file to change the live cursor; the managed Umbriel values remain stored here.",
        Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnErrorContainer)
    ));
    status->addChild(std::move(warning));
  }
  auto rescanRow = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  rescanRow->addChild(ui::spacer());
  rescanRow->addChild(ui::button({
      .text = "Refresh",
      .fontSize = Style::fontSizeCaption * scale,
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() {
        refreshEnvironment();
        reloadCursorThemes();
        requestRebuild();
      },
  }));
  status->addChild(std::move(rescanRow));

  Flex* themesSection = addSection(*page, "Cursor themes", scale);
  themesSection->addChild(makeLabel(
      "Selecting a theme writes Umbriel [input.cursor], GTK cursor keys, and the GSettings cursor theme.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  auto defaultRow = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .paddingV = Style::spaceXs * scale,
      .fillWidth = true,
  });
  defaultRow->addChild(ui::radioButton({
      .checked = systemDefaultSelected,
      .scale = scale,
      .onChange =
          [this](bool checked) {
            if (!checked) {
              return;
            }
            m_cursorDraft.resetThemeOnly();
            m_applyNotice.clear();
            m_applyNoticeError = false;
            requestRebuild();
          },
  }));
  auto defaultText = ui::column({
      .align = FlexAlign::Stretch,
      .gap = 1.0F * scale,
      .flexGrow = 1.0F,
  });
  defaultText->addChild(makeLabel(
      "System default", Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
  ));
  defaultText->addChild(makeLabel(
      "Remove the managed cursor theme and reset GSettings, keeping the selected size.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  defaultRow->addChild(std::move(defaultText));
  themesSection->addChild(std::move(defaultRow));
  themesSection->addChild(ui::separator({}));

  const auto addThemeRow = [&](const cursor_theme::Theme* theme, std::string_view id, std::string_view name,
                               bool missing) {
    auto row = ui::row({
        .align = FlexAlign::Center,
        .gap = Style::spaceSm * scale,
        .paddingV = Style::spaceXs * scale,
        .fillWidth = true,
    });
    const bool current = id == effective.liveTheme;
    const bool staged = id == m_cursorDraft.theme && m_cursorDraft.theme != m_cursorDraft.loadedTheme;
    row->addChild(ui::radioButton({
        .checked = !m_cursorDraft.resetAll && !m_cursorDraft.resetTheme && m_cursorDraft.theme == id,
        .enabled = !missing,
        .scale = scale,
        .onChange =
            [this, id = std::string(id), missing](bool checked) {
              if (!checked || missing) {
                return;
              }
              if (m_cursorDraft.resetAll) {
                m_cursorDraft.size = m_cursorDraft.loadedSize;
              }
              m_cursorDraft.theme = id;
              m_cursorDraft.resetTheme = false;
              m_cursorDraft.resetAll = false;
              m_applyNotice.clear();
              m_applyNoticeError = false;
              requestRebuild();
            },
    }));

    auto preview = ui::row({
        .align = FlexAlign::Center,
        .gap = 2.0F * scale,
    });
    static constexpr std::string_view kPreviewCursors[] = {"left_ptr", "xterm", "hand2", "watch"};
    for (const std::string_view cursorName : kPreviewCursors) {
      preview->addChild(makePreview(missing ? std::string_view{} : id, cursorName, 24.0F * scale, 24));
    }
    row->addChild(std::move(preview));

    auto text = ui::column({
        .align = FlexAlign::Stretch,
        .gap = 1.0F * scale,
        .flexGrow = 1.0F,
    });
    auto titleRow = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * scale,
    });
    titleRow->addChild(makeLabel(
        name.empty() ? id : name, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurface),
        FontWeight::Bold
    ));
    if (current) {
      titleRow->addChild(makeBadge(
          "Current", colorSpecFromRole(ColorRole::Primary, 0.16F), colorSpecFromRole(ColorRole::Primary), scale
      ));
    }
    if (staged) {
      titleRow->addChild(makeBadge(
          "Staged", colorSpecFromRole(ColorRole::Secondary, 0.16F), colorSpecFromRole(ColorRole::Secondary), scale
      ));
    }
    if (effective.themeShadowed && id == m_cursorDraft.theme) {
      titleRow->addChild(makeBadge(
          "Not active", colorSpecFromRole(ColorRole::ErrorContainer, 0.3F),
          colorSpecFromRole(ColorRole::Error), scale
      ));
    }
    if (missing) {
      titleRow->addChild(makeBadge(
          "Missing", colorSpecFromRole(ColorRole::ErrorContainer, 0.3F), colorSpecFromRole(ColorRole::Error), scale
      ));
    }
    text->addChild(std::move(titleRow));
    text->addChild(makeLabel(id, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)));
    row->addChild(std::move(text));
    themesSection->addChild(std::move(row));
    themesSection->addChild(ui::separator({}));
  };

  std::vector<std::string> missingIds;
  if (!effective.liveTheme.empty() && !knownTheme(effective.liveTheme)) {
    missingIds.push_back(effective.liveTheme);
  }
  if (!m_cursorDraft.theme.empty() && !knownTheme(m_cursorDraft.theme)
      && std::ranges::find(missingIds, m_cursorDraft.theme) == missingIds.end()) {
    missingIds.push_back(m_cursorDraft.theme);
  }
  std::size_t missingShown = 0;
  for (const std::string& id : missingIds) {
    if (matches(id, id)) {
      addThemeRow(nullptr, id, id, true);
      ++missingShown;
    }
  }

  std::vector<const cursor_theme::Theme*> visibleThemes;
  visibleThemes.reserve(m_cursorThemes.size());
  for (const cursor_theme::Theme& theme : m_cursorThemes) {
    if (!matches(theme.id, theme.name.empty() ? theme.id : theme.name)) {
      continue;
    }
    visibleThemes.push_back(&theme);
  }
  std::ranges::sort(visibleThemes, [&effective, this](const cursor_theme::Theme* lhs, const cursor_theme::Theme* rhs) {
    const bool lhsCurrent = lhs->id == effective.liveTheme;
    const bool rhsCurrent = rhs->id == effective.liveTheme;
    if (lhsCurrent != rhsCurrent) {
      return lhsCurrent;
    }
    const bool lhsStaged = lhs->id == m_cursorDraft.theme && lhs->id != effective.liveTheme;
    const bool rhsStaged = rhs->id == m_cursorDraft.theme && rhs->id != effective.liveTheme;
    if (lhsStaged != rhsStaged) {
      return lhsStaged;
    }
    const std::string lhsName = StringUtils::toLower(lhs->name.empty() ? lhs->id : lhs->name);
    const std::string rhsName = StringUtils::toLower(rhs->name.empty() ? rhs->id : rhs->name);
    if (lhsName != rhsName) {
      return lhsName < rhsName;
    }
    return lhs->id < rhs->id;
  });
  for (const cursor_theme::Theme* theme : visibleThemes) {
    addThemeRow(theme, theme->id, theme->name.empty() ? theme->id : theme->name, false);
  }

  if (visibleThemes.empty() && missingShown == 0) {
    Flex* empty = addSection(*page, "No cursor themes", scale);
    const std::string emptyMessage = !query.empty() ? "No cursor themes match \"" + query + "\"."
        : (m_cursorThemes.empty() ? (m_cursorError.empty() ? "No cursor themes were found." : m_cursorError)
                                  : "No visible cursor themes.");
    empty->addChild(makeLabel(
        emptyMessage, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    empty->addChild(makeLabel(
        "Searched paths:", Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    for (const std::filesystem::path& directory : xdg::cursorSearchDirs()) {
      empty->addChild(makeLabel(
          "  " + directory.string(), Style::fontSizeCaption * scale,
          colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
    }
    auto actions = ui::row({
        .align = FlexAlign::Center,
        .gap = Style::spaceSm * scale,
        .fillWidth = true,
    });
    actions->addChild(ui::spacer());
    actions->addChild(ui::button({
        .text = "Refresh",
        .fontSize = Style::fontSizeCaption * scale,
        .variant = ButtonVariant::Outline,
        .minHeight = Style::controlHeightSm * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceSm * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = [this]() {
          refreshEnvironment();
          reloadCursorThemes();
          requestRebuild();
        },
    }));
    empty->addChild(std::move(actions));
  }

  Flex* sizeSection = addSection(*page, "Size", scale);
  auto sizeRow = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  sizeRow->addChild(makeLabel(
      "Cursor size", Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
  ));
  sizeRow->addChild(ui::spacer());
  sizeRow->addChild(ui::stepper({
      .minValue = 1,
      .maxValue = 512,
      .step = 1,
      .value = m_cursorDraft.size,
      .scale = scale,
      .valueSuffix = " px",
      .width = 170.0F * scale,
      .onValueCommitted =
          [this](int value) {
            m_cursorDraft.setSize(std::clamp(value, 1, 512));
            m_applyNotice.clear();
            m_applyNoticeError = false;
            requestRebuild();
          },
  }));
  sizeSection->addChild(std::move(sizeRow));
  sizeSection->addChild(makeLabel(
      "Umbriel applies the managed size on config reload. GTK and GSettings receive the same value.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  Flex* previewSection = addSection(*page, "Preview", scale);
  const std::string previewTheme = m_cursorDraft.resetAll || m_cursorDraft.resetTheme || m_cursorDraft.theme.empty()
      ? effective.liveTheme
      : m_cursorDraft.theme;
  const int previewPixels = std::clamp(m_cursorDraft.size, 1, 256);
  const float previewBox = static_cast<float>(previewPixels) * scale;
  previewSection->addChild(makeLabel(
      "left_ptr · " + std::to_string(m_cursorDraft.size) + " px", Style::fontSizeCaption * scale,
      colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  auto preview = ui::row({
      .align = FlexAlign::Center,
      .justify = FlexJustify::Center,
      .gap = Style::spaceSm * scale,
      .padding = Style::spaceMd * scale,
      .fill = colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.35F),
      .radius = Style::scaledRadiusMd(scale),
      .fillWidth = true,
  });
  preview->addChild(makePreview(previewTheme, "left_ptr", std::max(previewBox, 32.0F * scale), m_cursorDraft.size));
  previewSection->addChild(std::move(preview));
  previewSection->addChild(makeLabel(
      "Large preview uses the selected size, with a minimum of 32 px and a maximum of 256 px for layout.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  Flex* integration = addSection(*page, "Apply", scale);
  addStatusRow(*integration, "Unapplied edits", hasPendingChanges() ? "Yes" : "No", scale);
  integration->addChild(makeLabel(
      "Reset Page stages removal of the managed Umbriel cursor keys, GTK keys, and GSettings values. Apply "
      "publishes Umbriel TOML when changed and updates GTK/GSettings externally.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  auto actions = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  actions->addChild(ui::button({
      .text = "Reset Page",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = true,
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { resetCursorsPage(); },
  }));
  actions->addChild(ui::spacer());
  actions->addChild(ui::button({
      .text = "Discard",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges(),
      .variant = ButtonVariant::Ghost,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { discardChanges(); },
  }));
  actions->addChild(ui::button({
      .text = "Apply",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges() && m_store.loaded(),
      .variant = ButtonVariant::Primary,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceMd * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { applyChanges(); },
  }));
  integration->addChild(std::move(actions));

  (void)renderer;
  return page;
}

std::unique_ptr<Node> SettingsWindow::buildDefaultAppsPage(Renderer& renderer, float scale) {
  auto page = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceMd * scale,
  });

  addGeneralNotice(*page, scale);

  page->addChild(buildPageHero(
      "world", "Default Apps",
      "Only $XDG_CONFIG_HOME/mimeapps.list is written. Lower-precedence mimeapps files and desktop-entry "
      "MIME declarations remain read-only inputs.",
      scale
  ));

  const std::string iconTheme = icons::effectiveTheme(m_iconThemes).theme;
  const std::vector<std::filesystem::path> overrides = mime_apps::desktopSpecificFiles();
  std::size_t explicitDefaults = 0;
  for (const auto& [id, choice] : m_defaultApps.loadedChoices) {
    (void)id;
    if (choice.has_value()) {
      ++explicitDefaults;
    }
  }

  const auto choiceFor = [this](const default_apps::Category& category) {
    if (m_defaultApps.resetRequested) {
      return std::optional<std::string>{};
    }
    const auto found = m_defaultApps.choices.find(category.id);
    return found == m_defaultApps.choices.end() ? std::optional<std::string>{} : found->second;
  };
  const auto appName = [this](std::string_view id) {
    const desktop_entry::App* app = desktop_entry::find(m_appCatalog, id);
    return app == nullptr ? std::string(id) : app->name;
  };
  const auto makeAppIcon = [&](const desktop_entry::App& app, float box) -> std::unique_ptr<Node> {
    const auto imageFor = [&](const std::string& path) -> std::unique_ptr<Node> {
      return ui::image({
          .fit = ImageFit::Contain,
          .width = box,
          .height = box,
          .configure =
              [&renderer, path, box](Image& image) {
                image.setSourceFile(renderer, path, {.targetSize = static_cast<int>(box * 2.0F), .mipmap = true});
              },
      });
    };
    std::error_code ec;
    if (!app.icon.empty() && app.icon.front() == '/') {
      if (std::filesystem::is_regular_file(app.icon, ec) && !ec) {
        return imageFor(app.icon);
      }
    } else if (!app.icon.empty()) {
      if (const std::optional<std::filesystem::path> path =
              icon_theme::findIcon(m_iconThemes, iconTheme, app.icon, 24, 1);
          path.has_value()) {
        return imageFor(path->string());
      }
    }
    return ui::glyph({
        .glyph = "apps",
        .glyphSize = box * 0.75F,
        .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
    });
  };

  Flex* status = addSection(*page, "Status", scale);
  addStatusRow(*status, "MIME apps file", mime_apps::writablePath().string(), scale, true);
  addStatusRow(*status, "Desktop entries", std::to_string(m_appCatalog.apps.size()), scale);
  addStatusRow(*status, "Explicit defaults", std::to_string(explicitDefaults), scale);
  addStatusRow(*status, "Catalog", m_appsLoaded ? "Loaded" : "Not scanned", scale);
  if (!m_appsError.empty()) {
    addStatusRow(*status, "Scan", m_appsError, scale, true);
  }
  for (const std::filesystem::path& path : overrides) {
    addStatusRow(*status, "Override warning", path.string() + " can shadow the generic file", scale, true);
  }
  status->addChild(makeLabel(
      "Desktop-specific mimeapps files take precedence over $XDG_CONFIG_HOME/mimeapps.list. This page writes "
      "only the generic config-home file.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  auto rescanRow = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  rescanRow->addChild(ui::spacer());
  rescanRow->addChild(ui::button({
      .text = "Rescan applications",
      .fontSize = Style::fontSizeCaption * scale,
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { reloadAppCatalog(); requestRebuild(); },
  }));
  status->addChild(std::move(rescanRow));

  if (m_appCatalog.apps.empty()) {
    Flex* emptyApps = addSection(*page, "No applications", scale);
    emptyApps->addChild(makeLabel(
        m_appsError.empty() ? "No desktop entries were found." : m_appsError,
        Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    emptyApps->addChild(makeLabel(
        "Searched paths:", Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    for (const std::filesystem::path& directory : applicationDirs()) {
      emptyApps->addChild(makeLabel(
          "  " + directory.string(), Style::fontSizeCaption * scale,
          colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
    }
    auto actions = ui::row({
        .align = FlexAlign::Center,
        .gap = Style::spaceSm * scale,
        .fillWidth = true,
    });
    actions->addChild(ui::spacer());
    actions->addChild(ui::button({
        .text = "Rescan applications",
        .fontSize = Style::fontSizeCaption * scale,
        .variant = ButtonVariant::Outline,
        .minHeight = Style::controlHeightSm * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceSm * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = [this]() { reloadAppCatalog(); requestRebuild(); },
    }));
    emptyApps->addChild(std::move(actions));
  }

  const std::string query = m_searchQuery;
  const bool expanded = !m_expandedCategory.empty();
  const auto categoryMatches = [&](const default_apps::Category& category) {
    if (query.empty()) {
      return true;
    }
    const std::optional<std::string> choice = choiceFor(category);
    const std::optional<std::string> effective = default_apps::effectiveChoice(category, m_appCatalog);
    if (StringUtils::containsInsensitive(category.title, query)
        || (choice.has_value() && StringUtils::containsInsensitive(*choice, query))
        || (choice.has_value() && StringUtils::containsInsensitive(appName(*choice), query))
        || (effective.has_value() && StringUtils::containsInsensitive(*effective, query))
        || (effective.has_value() && StringUtils::containsInsensitive(appName(*effective), query))) {
      return true;
    }
    return std::ranges::any_of(category.mimeTypes, [&query](const std::string& mime) {
      return StringUtils::containsInsensitive(mime, query);
    });
  };

  std::size_t visibleCategories = 0;
  Flex* categories = addSection(*page, "Categories", scale);
  for (const default_apps::Category& category : default_apps::categories()) {
    if (!expanded && !categoryMatches(category)) {
      continue;
    }
    ++visibleCategories;
    const std::optional<std::string> choice = choiceFor(category);
    const std::optional<std::string> effective = default_apps::effectiveChoice(category, m_appCatalog);
    const bool categoryExpanded = m_expandedCategory == category.id;

    auto row = ui::row({
        .align = FlexAlign::Center,
        .gap = Style::spaceSm * scale,
        .paddingV = Style::spaceXs * scale,
        .fillWidth = true,
    });
    row->addChild(ui::glyph({
        .glyph = category.glyph,
        .glyphSize = 22.0F * scale,
        .color = colorSpecFromRole(ColorRole::Primary),
    }));
    auto text = ui::column({
        .align = FlexAlign::Stretch,
        .gap = 1.0F * scale,
        .flexGrow = 1.0F,
    });
    auto titleRow = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * scale,
    });
    titleRow->addChild(makeLabel(
        category.title, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
    ));
    if (categoryExpanded) {
      titleRow->addChild(makeBadge(
          "Open", colorSpecFromRole(ColorRole::Primary, 0.16F), colorSpecFromRole(ColorRole::Primary), scale
      ));
    }
    text->addChild(std::move(titleRow));

    std::string current;
    if (choice.has_value()) {
      const desktop_entry::App* app = desktop_entry::find(m_appCatalog, *choice);
      current = app == nullptr ? *choice + "  (not installed)" : app->name;
    } else if (effective.has_value()) {
      current = "Automatic — " + appName(*effective);
    } else {
      current = "No associated app";
    }
    text->addChild(makeLabel(
        current, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    row->addChild(std::move(text));
    row->addChild(ui::button({
        .text = categoryExpanded ? "Close" : "Change",
        .fontSize = Style::fontSizeMini * scale,
        .variant = ButtonVariant::Ghost,
        .minHeight = Style::controlHeightSm * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceSm * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick =
            [this, id = category.id, categoryExpanded]() {
              if (categoryExpanded) {
                m_expandedCategory.clear();
              } else {
                m_expandedCategory = id;
              }
              requestRebuild();
            },
    }));
    categories->addChild(std::move(row));

    if (!categoryExpanded) {
      categories->addChild(ui::separator({}));
      continue;
    }

    const std::vector<std::string> associations =
        category.mimeTypes.empty() ? std::vector<std::string>{}
                                   : mime_apps::associationsFor(category.mimeTypes.front(), m_appCatalog);
    const std::vector<std::string> allCandidates = default_apps::candidates(category, m_appCatalog, associations);
    std::vector<const desktop_entry::App*> filtered;
    for (const std::string& id : allCandidates) {
      const desktop_entry::App* app = desktop_entry::find(m_appCatalog, id);
      if (app == nullptr) {
        continue;
      }
      if (!query.empty() && !StringUtils::containsInsensitive(app->name, query)
          && !StringUtils::containsInsensitive(app->id, query)
          && !StringUtils::containsInsensitive(app->genericName, query)) {
        continue;
      }
      filtered.push_back(app);
    }
    const bool truncated = filtered.size() > 60;
    if (truncated) {
      filtered.resize(60);
    }

    auto picker = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * scale,
        .padding = Style::spaceMd * scale,
        .fill = colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.3F),
        .radius = Style::scaledRadiusMd(scale),
        .fillWidth = true,
    });
    auto automatic = ui::row({
        .align = FlexAlign::Center,
        .gap = Style::spaceSm * scale,
        .paddingV = Style::spaceXs * scale,
        .fillWidth = true,
    });
    automatic->addChild(ui::radioButton({
        .checked = !choice.has_value(),
        .scale = scale,
        .onChange =
            [this, categoryId = category.id](bool checked) {
              if (!checked) {
                return;
              }
              m_defaultApps.choose(categoryId, std::nullopt);
              m_applyNotice.clear();
              m_applyNoticeError = false;
              requestRebuild();
            },
    }));
    auto automaticText = ui::column({
        .align = FlexAlign::Stretch,
        .gap = 1.0F * scale,
        .flexGrow = 1.0F,
    });
    automaticText->addChild(makeLabel(
        "Automatic", Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
    ));
    automaticText->addChild(makeLabel(
        effective.has_value() ? "Currently resolves to " + appName(*effective) + "."
                              : "No associated application is available.",
        Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    automatic->addChild(std::move(automaticText));
    picker->addChild(std::move(automatic));
    picker->addChild(ui::separator({}));

    if (filtered.empty()) {
      picker->addChild(makeLabel(
          !query.empty() ? "No applications match \"" + query + "\"." : "No candidate applications were found.",
          Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
    }
    for (const desktop_entry::App* app : filtered) {
      auto candidate = ui::row({
          .align = FlexAlign::Center,
          .gap = Style::spaceSm * scale,
          .paddingV = Style::spaceXs * scale,
          .fillWidth = true,
      });
      candidate->addChild(ui::radioButton({
          .checked = choice.has_value() && *choice == app->id,
          .scale = scale,
          .onChange =
              [this, categoryId = category.id, appId = app->id](bool checked) {
                if (!checked) {
                  return;
                }
                m_defaultApps.choose(categoryId, appId);
                m_applyNotice.clear();
                m_applyNoticeError = false;
                requestRebuild();
              },
      }));
      candidate->addChild(makeAppIcon(*app, 24.0F * scale));
      auto candidateText = ui::column({
          .align = FlexAlign::Stretch,
          .gap = 1.0F * scale,
          .flexGrow = 1.0F,
      });
      auto candidateTitle = ui::row({
          .align = FlexAlign::Center,
          .wrap = true,
          .gap = Style::spaceXs * scale,
      });
      candidateTitle->addChild(makeLabel(
          app->name, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
      ));
      if (effective.has_value() && *effective == app->id) {
        candidateTitle->addChild(makeBadge(
            "Current", colorSpecFromRole(ColorRole::Primary, 0.16F), colorSpecFromRole(ColorRole::Primary), scale
        ));
      }
      if (app->noDisplay) {
        candidateTitle->addChild(makeBadge(
            "Hidden from menus", colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.65F),
            colorSpecFromRole(ColorRole::OnSurfaceVariant), scale
        ));
      }
      if (std::ranges::find(associations, app->id) == associations.end()) {
        candidateTitle->addChild(makeBadge(
            "Not associated", colorSpecFromRole(ColorRole::Secondary, 0.14F),
            colorSpecFromRole(ColorRole::Secondary), scale
        ));
      }
      candidateText->addChild(std::move(candidateTitle));
      candidateText->addChild(makeLabel(
          app->id, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
      candidate->addChild(std::move(candidateText));
      picker->addChild(std::move(candidate));
      picker->addChild(ui::separator({}));
    }
    if (truncated) {
      picker->addChild(makeLabel(
          "Search to narrow.", Style::fontSizeCaption * scale,
          colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
    }
    categories->addChild(std::move(picker));
    categories->addChild(ui::separator({}));
  }

  if (!expanded && visibleCategories == 0) {
    Flex* empty = addSection(*page, "No categories", scale);
    empty->addChild(makeLabel(
        "No categories match \"" + query + "\".", Style::fontSizeBody * scale,
        colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    empty->addChild(makeLabel(
        "Application paths:", Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    for (const std::filesystem::path& directory : applicationDirs()) {
      empty->addChild(makeLabel(
          "  " + directory.string(), Style::fontSizeCaption * scale,
          colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
    }
    auto actions = ui::row({
        .align = FlexAlign::Center,
        .gap = Style::spaceSm * scale,
        .fillWidth = true,
    });
    actions->addChild(ui::spacer());
    actions->addChild(ui::button({
        .text = "Rescan applications",
        .fontSize = Style::fontSizeCaption * scale,
        .variant = ButtonVariant::Outline,
        .minHeight = Style::controlHeightSm * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceSm * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = [this]() { reloadAppCatalog(); requestRebuild(); },
    }));
    empty->addChild(std::move(actions));
  }

  Flex* integration = addSection(*page, "Apply", scale);
  addStatusRow(*integration, "Unapplied edits", hasPendingChanges() ? "Yes" : "No", scale);
  integration->addChild(makeLabel(
      "Reset Page stages removal of every category MIME default from $XDG_CONFIG_HOME/mimeapps.list. "
      "Lower-precedence files are never edited, so their defaults can show through after reset.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  auto actions = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  actions->addChild(ui::button({
      .text = "Reset Page",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = true,
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { resetDefaultAppsPage(); },
  }));
  actions->addChild(ui::spacer());
  actions->addChild(ui::button({
      .text = "Discard",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges(),
      .variant = ButtonVariant::Ghost,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { discardChanges(); },
  }));
  actions->addChild(ui::button({
      .text = "Apply",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges() && m_store.loaded(),
      .variant = ButtonVariant::Primary,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceMd * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { applyChanges(); },
  }));
  integration->addChild(std::move(actions));

  (void)renderer;
  return page;
}

std::string SettingsWindow::outputPath(std::string_view output, std::string_view key) const {
  return std::format("output.{}.{}", output, key);
}

bool SettingsWindow::outputOverridden(std::string_view output, std::string_view key) const {
  return m_store.contains(outputPath(output, key));
}

bool SettingsWindow::outputBool(std::string_view output, std::string_view key, bool fallback) const {
  if (const toml::node* node = m_store.get(outputPath(output, key)); node != nullptr) {
    return node->value<bool>().value_or(fallback);
  }
  return fallback;
}

double SettingsWindow::outputDouble(std::string_view output, std::string_view key, double fallback) const {
  if (const toml::node* node = m_store.get(outputPath(output, key)); node != nullptr) {
    if (const auto value = node->value<double>(); value.has_value()) {
      return *value;
    }
    if (const auto value = node->value<int>(); value.has_value()) {
      return static_cast<double>(*value);
    }
  }
  return fallback;
}

std::optional<std::string> SettingsWindow::outputString(std::string_view output, std::string_view key) const {
  if (const toml::node* node = m_store.get(outputPath(output, key)); node != nullptr) {
    return node->value<std::string>();
  }
  return std::nullopt;
}

std::optional<int> SettingsWindow::outputInt(std::string_view output, std::string_view key) const {
  if (const toml::node* node = m_store.get(outputPath(output, key)); node != nullptr) {
    return node->value<int>();
  }
  return std::nullopt;
}

std::pair<int, int> SettingsWindow::outputPosition(const umbriel::Output& output) const {
  if (const toml::node* node = m_store.get(outputPath(output.name, "position")); node != nullptr) {
    if (const toml::array* array = node->as_array(); array != nullptr && array->size() >= 2) {
      const auto x = array->get(0)->value<int>();
      const auto y = array->get(1)->value<int>();
      if (x.has_value() && y.has_value()) {
        return {*x, *y};
      }
    }
  }
  return {output.x, output.y};
}

void SettingsWindow::setOutputBool(std::string_view output, std::string_view key, bool value) {
  m_store.setBool(outputPath(output, key), value);
  m_applyNotice.clear();
  m_applyNoticeError = false;
  requestRebuild();
}

void SettingsWindow::setOutputDouble(std::string_view output, std::string_view key, double value) {
  m_store.setDouble(outputPath(output, key), value);
  m_applyNotice.clear();
  m_applyNoticeError = false;
  requestRebuild();
}

void SettingsWindow::setOutputString(std::string_view output, std::string_view key, std::string_view value) {
  if (value.empty()) {
    (void)m_store.remove(outputPath(output, key));
  } else {
    m_store.setString(outputPath(output, key), value);
  }
  m_applyNotice.clear();
  m_applyNoticeError = false;
  requestRebuild();
}

void SettingsWindow::setOutputInt(std::string_view output, std::string_view key, int value) {
  m_store.setInt(outputPath(output, key), value);
  m_applyNotice.clear();
  m_applyNoticeError = false;
  requestRebuild();
}

void SettingsWindow::setOutputPosition(std::string_view output, int x, int y) {
  m_store.setIntArray(outputPath(output, "position"), {x, y});
  m_applyNotice.clear();
  m_applyNoticeError = false;
  requestRebuild();
}

void SettingsWindow::resetOutput(std::string_view output) {
  static constexpr std::string_view kKeys[] = {
      "enabled",
      "mode",
      "position",
      "scale",
      "transform",
      "workspaces",
      "min_workspaces",
      "vrr",
      "hdr",
      "sdr_white",
      "sdr_transfer",
      "bit_depth",
      "direct_scanout",
      "tearing",
      "focus_at_startup",
  };
  for (const std::string_view key : kKeys) {
    (void)m_store.remove(outputPath(output, key));
  }
  m_applyNotice.clear();
  m_applyNoticeError = false;
  requestRebuild();
}

void SettingsWindow::resetDisplaysPage() {
  if (const toml::table* outputs = m_store.getTable("output"); outputs != nullptr) {
    std::vector<std::string> names;
    names.reserve(outputs->size());
    for (const auto& [key, node] : *outputs) {
      (void)node;
      names.emplace_back(key.str());
    }
    for (const std::string& name : names) {
      resetOutput(name);
    }
  }
  m_applyNotice = "Display overrides are staged for removal. Review and press Apply.";
  m_applyNoticeError = false;
  requestRebuild();
}

void SettingsWindow::refreshEnvironment() {
  m_state = umbriel::query(m_state.configPath);
  m_keybindModKey = effectiveModKey().value_or("Super");
  requestRebuild();
}

std::unique_ptr<Node> SettingsWindow::buildDisplayArrangement(float scale) {
  struct CanvasItem {
    std::string name;
    std::string description;
    std::string mode;
    int x = 0;
    int y = 0;
    float width = 0.0F;
    float height = 0.0F;
    bool enabled = true;
  };

  struct DragState {
    bool active = false;
    bool moved = false;
    std::string name;
    float pressSceneX = 0.0F;
    float pressSceneY = 0.0F;
    int startX = 0;
    int startY = 0;
    int previewX = 0;
    int previewY = 0;
  };

  std::vector<CanvasItem> items;
  items.reserve(m_state.outputs.size());
  for (const umbriel::Output& output : m_state.outputs) {
    const std::string mode = outputString(output.name, "mode").value_or(output.mode);
    auto [modeWidth, modeHeight] = modeDimensions(mode);
    if (modeWidth <= 0 || modeHeight <= 0) {
      modeWidth = output.width;
      modeHeight = output.height;
    }
    const double outputScale = std::max(0.01, outputDouble(output.name, "scale", output.scale));
    const std::string transform = outputString(output.name, "transform").value_or(output.transform);
    float logicalWidth = static_cast<float>(modeWidth) / static_cast<float>(outputScale);
    float logicalHeight = static_cast<float>(modeHeight) / static_cast<float>(outputScale);
    if (rotatedTransform(transform)) {
      std::swap(logicalWidth, logicalHeight);
    }
    const auto [x, y] = outputPosition(output);
    items.push_back(CanvasItem{
        .name = output.name,
        .description = output.description,
        .mode = mode,
        .x = x,
        .y = y,
        .width = std::max(1.0F, logicalWidth),
        .height = std::max(1.0F, logicalHeight),
        .enabled = outputBool(output.name, "enabled", output.enabled),
    });
  }

  auto canvas = ui::box({
      .fill = colorSpecFromRole(ColorRole::SurfaceContainer, 0.34F),
      .border = colorSpecFromRole(ColorRole::OutlineVariant, 0.45F),
      .borderWidth = 1.0F * scale,
      .radius = Style::scaledRadiusMd(scale),
      .width = kCanvasWidth * scale,
      .height = kCanvasHeight * scale,
  });
  canvas->setClipChildren(true);

  if (items.empty()) {
    auto empty = ui::column({
        .align = FlexAlign::Center,
        .justify = FlexJustify::Center,
        .width = kCanvasWidth * scale,
        .height = kCanvasHeight * scale,
    });
    empty->addChild(makeLabel(
        "No displays detected", Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    canvas->addChild(std::move(empty));
    return canvas;
  }

  float minX = std::numeric_limits<float>::max();
  float minY = std::numeric_limits<float>::max();
  float maxX = std::numeric_limits<float>::lowest();
  float maxY = std::numeric_limits<float>::lowest();
  for (const CanvasItem& item : items) {
    minX = std::min(minX, static_cast<float>(item.x));
    minY = std::min(minY, static_cast<float>(item.y));
    maxX = std::max(maxX, static_cast<float>(item.x) + item.width);
    maxY = std::max(maxY, static_cast<float>(item.y) + item.height);
  }

  const float modelWidth = std::max(1.0F, maxX - minX);
  const float modelHeight = std::max(1.0F, maxY - minY);
  const float availableWidth = std::max(1.0F, kCanvasWidth * scale - 2.0F * kCanvasPadding * scale);
  const float availableHeight = std::max(1.0F, kCanvasHeight * scale - 2.0F * kCanvasPadding * scale);
  const float canvasScale = std::clamp(
      std::min(availableWidth / modelWidth, availableHeight / modelHeight), 0.02F * scale, 0.65F * scale
  );
  const float originX = kCanvasPadding * scale;
  const float originY = kCanvasPadding * scale;

  const auto snapPosition = [items, canvasScale](std::string_view name, int x, int y, float width, float height) {
    const float threshold = kSnapDistance / std::max(0.01F, canvasScale);
    for (const CanvasItem& other : items) {
      if (other.name == name || !other.enabled) {
        continue;
      }
      const float otherX = static_cast<float>(other.x);
      const float otherY = static_cast<float>(other.y);
      const float otherRight = otherX + other.width;
      const float otherBottom = otherY + other.height;
      const float right = static_cast<float>(x) + width;
      const float bottom = static_cast<float>(y) + height;
      const bool verticalOverlap = bottom > otherY && static_cast<float>(y) < otherBottom;
      const bool horizontalOverlap = right > otherX && static_cast<float>(x) < otherRight;
      if (verticalOverlap && std::abs(right - otherX) <= threshold) {
        x = static_cast<int>(std::lround(otherX - width));
      } else if (verticalOverlap && std::abs(static_cast<float>(x) - otherRight) <= threshold) {
        x = static_cast<int>(std::lround(otherRight));
      }
      if (horizontalOverlap && std::abs(bottom - otherY) <= threshold) {
        y = static_cast<int>(std::lround(otherY - height));
      } else if (horizontalOverlap && std::abs(static_cast<float>(y) - otherBottom) <= threshold) {
        y = static_cast<int>(std::lround(otherBottom));
      }
    }
    return std::pair{x, y};
  };

  for (const CanvasItem& item : items) {
    const float width = std::max(44.0F * scale, item.width * canvasScale);
    const float height = std::max(32.0F * scale, item.height * canvasScale);
    const float x = originX + (static_cast<float>(item.x) - minX) * canvasScale;
    const float y = originY + (static_cast<float>(item.y) - minY) * canvasScale;
    const bool selected = m_selectedOutput == item.name;

    auto area = ui::inputArea({});
    area->setPosition(x, y);
    area->setSize(width, height);
    area->setZIndex(10);
    area->setAcceptedButtons(InputArea::buttonMask(BTN_LEFT));
    auto* areaPtr = area.get();

    area->addChild(ui::box({
        .fill = colorSpecFromRole(selected ? ColorRole::Primary : ColorRole::Surface, selected ? 0.82F : 0.90F),
        .border = colorSpecFromRole(selected ? ColorRole::Primary : ColorRole::OutlineVariant, selected ? 0.95F : 0.75F),
        .borderWidth = (selected ? 2.0F : 1.0F) * scale,
        .radius = Style::scaledRadiusSm(scale),
        .width = width,
        .height = height,
    }));

    auto labels = ui::column({
        .align = FlexAlign::Center,
        .justify = FlexJustify::Center,
        .gap = 1.0F * scale,
        .width = width,
        .height = height,
    });
    labels->addChild(makeLabel(
        item.name, Style::fontSizeCaption * scale,
        colorSpecFromRole(selected ? ColorRole::OnPrimary : ColorRole::OnSurface), FontWeight::Bold
    ));
    if (!item.mode.empty()) {
      labels->addChild(makeLabel(
          item.mode, Style::fontSizeMini * scale,
          colorSpecFromRole(selected ? ColorRole::OnPrimary : ColorRole::OnSurfaceVariant)
      ));
    }
    if (!item.enabled) {
      labels->addChild(makeLabel(
          "Disabled", Style::fontSizeMini * scale,
          colorSpecFromRole(selected ? ColorRole::OnPrimary : ColorRole::Error)
      ));
    }
    area->addChild(std::move(labels));

    const auto state = std::make_shared<DragState>();
    area->setOnPress(
        [this, item, state, areaPtr, minX, minY, canvasScale, originX, originY](const InputArea::PointerData& data) {
          if (data.button != BTN_LEFT) {
            return;
          }
          if (data.pressed) {
            state->active = true;
            state->moved = false;
            state->name = item.name;
            state->pressSceneX = data.sceneX;
            state->pressSceneY = data.sceneY;
            state->startX = item.x;
            state->startY = item.y;
            state->previewX = item.x;
            state->previewY = item.y;
            return;
          }
          if (!state->active) {
            return;
          }
          state->active = false;
          m_selectedOutput = item.name;
          if (state->moved) {
            setOutputPosition(item.name, state->previewX, state->previewY);
          } else {
            requestRebuild();
          }
          (void)areaPtr;
          (void)minX;
          (void)minY;
          (void)canvasScale;
          (void)originX;
          (void)originY;
        }
    );
    area->setOnMotion(
        [state, areaPtr, item, canvasScale, originX, originY, minX, minY, snapPosition](const InputArea::PointerData& data) {
          if (!state->active || !areaPtr->pressed()) {
            return;
          }
          float absoluteX = 0.0F;
          float absoluteY = 0.0F;
          Node::absolutePosition(areaPtr, absoluteX, absoluteY);
          const float sceneX = absoluteX + data.localX;
          const float sceneY = absoluteY + data.localY;
          const float deltaX = sceneX - state->pressSceneX;
          const float deltaY = sceneY - state->pressSceneY;
          if (std::max(std::abs(deltaX), std::abs(deltaY)) >= 3.0F) {
            state->moved = true;
          }
          if (!state->moved) {
            return;
          }
          int nextX = static_cast<int>(
              std::lround(static_cast<float>(state->startX) + deltaX / std::max(0.01F, canvasScale))
          );
          int nextY = static_cast<int>(
              std::lround(static_cast<float>(state->startY) + deltaY / std::max(0.01F, canvasScale))
          );
          nextX = std::clamp(nextX, -20000, 20000);
          nextY = std::clamp(nextY, -20000, 20000);
          const auto [snappedX, snappedY] = snapPosition(item.name, nextX, nextY, item.width, item.height);
          state->previewX = std::clamp(snappedX, -20000, 20000);
          state->previewY = std::clamp(snappedY, -20000, 20000);
          areaPtr->setPosition(
              originX + (static_cast<float>(state->previewX) - minX) * canvasScale,
              originY + (static_cast<float>(state->previewY) - minY) * canvasScale
          );
        }
    );
    area->setOnCancel([state]() { state->active = false; });
    canvas->addChild(std::move(area));
  }
  return canvas;
}

std::unique_ptr<Node> SettingsWindow::buildDisplaysPage(Renderer& renderer, float scale) {
  auto page = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceMd * scale,
  });

  addGeneralNotice(*page, scale);

  page->addChild(buildPageHero(
      "device-desktop", "Displays",
      "Output configuration is written to the managed settings file as [output.<connector>] overrides. "
      "Enable, mode, position, workspace inventory and minimum, scale, rotation, VRR, and advanced display "
      "fields are available below.",
      scale
  ));

  const toml::table* managedOutputs = m_store.getTable("output");
  const std::size_t managedOutputCount = managedOutputs != nullptr ? managedOutputs->size() : 0;

  Flex* summary = addSection(*page, "Summary", scale);
  addStatusRow(*summary, "Outputs", std::to_string(m_state.outputs.size()), scale);
  addStatusRow(*summary, "Managed output tables", std::to_string(managedOutputCount), scale);
  addStatusRow(*summary, "Source", "umbriel outputs --json", scale, true);
  auto summaryActions = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  summaryActions->addChild(ui::button({
      .text = "Refresh",
      .fontSize = Style::fontSizeCaption * scale,
      .variant = ButtonVariant::Secondary,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { refreshEnvironment(); },
  }));
  summaryActions->addChild(ui::spacer());
  summaryActions->addChild(ui::button({
      .text = "Reset Displays",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = managedOutputCount > 0,
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { resetDisplaysPage(); },
  }));
  summary->addChild(std::move(summaryActions));

  Flex* arrangement = addSection(*page, "Arrangement", scale);
  arrangement->addChild(makeLabel(
      "Drag a display to update its logical position. Edges snap when they align with another display.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  arrangement->addChild(buildDisplayArrangement(scale));

  const auto addFooter = [&]() {
    Flex* integration = addSection(*page, "Apply", scale);
    addStatusRow(*integration, "Unapplied edits", hasPendingChanges() ? "Yes" : "No", scale);
    integration->addChild(makeLabel(
        "Apply writes staged output overrides to umbriel-settings.toml and reloads Umbriel. Reset Displays "
        "remains in Summary.",
        Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    auto actions = ui::row({
        .align = FlexAlign::Center,
        .gap = Style::spaceSm * scale,
        .fillWidth = true,
    });
    actions->addChild(ui::spacer());
    actions->addChild(ui::button({
        .text = "Discard",
        .fontSize = Style::fontSizeCaption * scale,
        .enabled = hasPendingChanges(),
        .variant = ButtonVariant::Ghost,
        .minHeight = Style::controlHeightSm * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceSm * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = [this]() { discardChanges(); },
    }));
    actions->addChild(ui::button({
        .text = "Apply",
        .fontSize = Style::fontSizeCaption * scale,
        .enabled = hasPendingChanges() && m_store.loaded(),
        .variant = ButtonVariant::Primary,
        .minHeight = Style::controlHeightSm * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceMd * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = [this]() { applyChanges(); },
    }));
    integration->addChild(std::move(actions));
  };

  if (m_state.outputs.empty()) {
    Flex* empty = addSection(*page, "No outputs", scale);
    empty->addChild(makeLabel(
        "Umbriel did not report any outputs. Start the settings app inside an active Umbriel session, or "
        "press Refresh after connecting a display.",
        Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    addFooter();
    return page;
  }

  const auto formatScale = [](double value) {
    std::string text = std::format("{:.3F}", value);
    while (!text.empty() && text.back() == '0') {
      text.pop_back();
    }
    if (!text.empty() && text.back() == '.') {
      text.pop_back();
    }
    return text + "×";
  };

  for (const umbriel::Output& output : m_state.outputs) {
    const bool anyOverride = [&]() {
      static constexpr std::string_view kKeys[] = {
          "enabled", "mode", "position", "scale", "transform", "workspaces", "min_workspaces",
          "vrr", "hdr", "bit_depth", "direct_scanout", "tearing", "focus_at_startup",
      };
      for (const std::string_view key : kKeys) {
        if (outputOverridden(output.name, key)) {
          return true;
        }
      }
      return false;
    }();

    auto card = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceSm * scale,
        .configure =
            [scale](Flex& flex) {
              flex.setCardStyle(scale, 0.42F);
              flex.setPadding(Style::cardPadding * scale);
            },
    });
    auto heading = ui::row({
        .align = FlexAlign::Center,
        .justify = FlexJustify::Start,
        .gap = Style::spaceSm * scale,
        .fillWidth = true,
    });
    auto headingText = ui::column({
        .align = FlexAlign::Stretch,
        .gap = 1.0F * scale,
        .flexGrow = 1.0F,
    });
    auto headingTitle = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * scale,
    });
    headingTitle->addChild(makeLabel(
        output.name, Style::fontSizeTitle * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
    ));
    if (anyOverride) {
      headingTitle->addChild(makeBadge(
          "Managed", colorSpecFromRole(ColorRole::Primary, 0.16F), colorSpecFromRole(ColorRole::Primary), scale
      ));
    }
    const std::string headingMode = outputString(output.name, "mode").value_or(output.mode);
    if (!headingMode.empty()) {
      headingTitle->addChild(makeBadge(
          headingMode, colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.7F),
          colorSpecFromRole(ColorRole::OnSurfaceVariant), scale
      ));
    }
    headingText->addChild(std::move(headingTitle));
    headingText->addChild(makeLabel(
        output.description, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    heading->addChild(std::move(headingText));

    heading->addChild(makeLabel(
        "Enabled", Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    heading->addChild(ui::toggle({
        .checked = outputBool(output.name, "enabled", output.enabled),
        .scale = scale,
        .onChange = [this, name = output.name](bool value) { setOutputBool(name, "enabled", value); },
    }));
    if (anyOverride) {
      heading->addChild(ui::button({
          .text = "Reset",
          .fontSize = Style::fontSizeMini * scale,
          .variant = ButtonVariant::Ghost,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick = [this, name = output.name]() { resetOutput(name); },
      }));
    }
    card->addChild(std::move(heading));

    const auto addRow = [&](std::string_view title, std::unique_ptr<Node> control) {
      auto row = ui::row({
          .align = FlexAlign::Center,
          .justify = FlexJustify::Start,
          .gap = Style::spaceSm * scale,
          .fillWidth = true,
      });
      auto label = makeLabel(title, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant));
      label->setMinWidth(92.0F * scale);
      row->addChild(std::move(label));
      control->setFlexGrow(1.0F);
      row->addChild(std::move(control));
      card->addChild(std::move(row));
    };

    // Mode choices. Include the effective managed mode when it is a custom
    // value that the connector did not advertise.
    std::vector<std::string> modes;
    for (const umbriel::OutputMode& mode : output.modes) {
      const std::string label = umbriel::formatOutputMode(mode.width, mode.height, mode.refreshMhz);
      if (!label.empty() && std::ranges::find(modes, label) == modes.end()) {
        modes.push_back(label);
      }
    }
    const std::optional<std::string> managedMode = outputString(output.name, "mode");
    const std::string effectiveMode = managedMode.value_or(output.mode);
    if (!effectiveMode.empty() && std::ranges::find(modes, effectiveMode) == modes.end()) {
      modes.push_back(effectiveMode);
    }
    auto modeRow = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * scale,
    });
    for (const std::string& mode : modes) {
      modeRow->addChild(ui::button({
          .text = mode,
          .fontSize = Style::fontSizeMini * scale,
          .variant = mode == effectiveMode ? ButtonVariant::Primary : ButtonVariant::Default,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick = [this, name = output.name, mode]() { setOutputString(name, "mode", mode); },
      }));
    }
    addRow("Mode", std::move(modeRow));

    // Scale choices.
    const double effectiveScale = outputDouble(output.name, "scale", output.scale);
    const std::vector<double> scales{0.75, 1.0, 1.25, 1.5, 1.75, 2.0, 2.5, 3.0};
    auto scaleRow = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * scale,
    });
    bool scaleInPresets = false;
    for (const double value : scales) {
      if (std::abs(value - effectiveScale) < 0.001) {
        scaleInPresets = true;
      }
      scaleRow->addChild(ui::button({
          .text = formatScale(value),
          .fontSize = Style::fontSizeMini * scale,
          .variant = std::abs(value - effectiveScale) < 0.001 ? ButtonVariant::Primary : ButtonVariant::Default,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick = [this, name = output.name, value]() { setOutputDouble(name, "scale", value); },
      }));
    }
    if (!scaleInPresets) {
      scaleRow->addChild(makeBadge(
          formatScale(effectiveScale), colorSpecFromRole(ColorRole::Primary, 0.16F),
          colorSpecFromRole(ColorRole::Primary), scale
      ));
    }
    addRow("Scale", std::move(scaleRow));

    // Transform choices.
    struct TransformChoice {
      std::string_view value;
      std::string_view label;
    };
    static constexpr TransformChoice kTransforms[] = {
        {"normal", "Normal"}, {"90", "90°"},       {"180", "180°"},   {"270", "270°"},
        {"flipped", "Flip"},  {"flipped-90", "F 90°"}, {"flipped-180", "F 180°"}, {"flipped-270", "F 270°"},
    };
    const std::string effectiveTransform = outputString(output.name, "transform").value_or(output.transform);
    auto transformRow = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * scale,
    });
    for (const TransformChoice& choice : kTransforms) {
      transformRow->addChild(ui::button({
          .text = std::string(choice.label),
          .fontSize = Style::fontSizeMini * scale,
          .variant = choice.value == effectiveTransform ? ButtonVariant::Primary : ButtonVariant::Default,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick = [this, name = output.name, value = std::string(choice.value)]() {
            setOutputString(name, "transform", value);
          },
      }));
    }
    addRow("Transform", std::move(transformRow));

    // Position.
    const auto [positionX, positionY] = outputPosition(output);
    auto positionRow = ui::row({
        .align = FlexAlign::Center,
        .gap = Style::spaceXs * scale,
    });
    positionRow->addChild(makeLabel(
        "X", Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    positionRow->addChild(ui::stepper({
        .minValue = -20000,
        .maxValue = 20000,
        .step = 10,
        .value = positionX,
        .scale = scale,
        .valueSuffix = " px",
        .width = 170.0F * scale,
        .onValueCommitted = [this, name = output.name, y = positionY](int value) {
          setOutputPosition(name, value, y);
        },
    }));
    positionRow->addChild(makeLabel(
        "Y", Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    positionRow->addChild(ui::stepper({
        .minValue = -20000,
        .maxValue = 20000,
        .step = 10,
        .value = positionY,
        .scale = scale,
        .valueSuffix = " px",
        .width = 170.0F * scale,
        .onValueCommitted = [this, name = output.name, x = positionX](int value) {
          setOutputPosition(name, x, value);
        },
    }));
    addRow("Position", std::move(positionRow));

    // Workspaces. Named lists are schema-valid but left for file management.
    const toml::node* workspacesNode = m_store.get(outputPath(output.name, "workspaces"));
    const toml::array* namedWorkspaces = workspacesNode != nullptr ? workspacesNode->as_array() : nullptr;
    const std::optional<int> fixedWorkspaceCount = outputInt(output.name, "workspaces");

    auto workspacesControl = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * scale,
    });
    if (namedWorkspaces != nullptr) {
      auto namedRow = ui::row({
          .align = FlexAlign::Center,
          .gap = Style::spaceXs * scale,
      });
      namedRow->addChild(makeBadge(
          std::format("Named list · {}", namedWorkspaces->size()), colorSpecFromRole(ColorRole::Primary, 0.16F),
          colorSpecFromRole(ColorRole::Primary), scale
      ));
      workspacesControl->addChild(std::move(namedRow));
      workspacesControl->addChild(makeLabel(
          "Named workspace lists are preserved and can be edited in the managed file or cleared with Reset.",
          Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
    } else {
      auto workspaceRow = ui::row({
          .align = FlexAlign::Center,
          .wrap = true,
          .gap = Style::spaceSm * scale,
      });
      workspaceRow->addChild(ui::segmented({
          .options = std::vector<ui::SegmentedOption>{
              {.label = "Dynamic"},
              {.label = "Fixed"},
          },
          .selectedIndex = fixedWorkspaceCount.has_value() ? 1U : 0U,
          .fontSize = Style::fontSizeCaption * scale,
          .scale = scale,
          .compact = true,
          .onChange = [this, name = output.name, fixedWorkspaceCount](std::size_t index) {
            if (index == 1) {
              // Fixed counts cannot coexist with min_workspaces.
              (void)m_store.remove(outputPath(name, "min_workspaces"));
              setOutputInt(name, "workspaces", fixedWorkspaceCount.value_or(1));
            } else {
              setOutputString(name, "workspaces", "dynamic");
            }
          },
      }));
      if (fixedWorkspaceCount.has_value()) {
        workspaceRow->addChild(ui::stepper({
            .minValue = 1,
            .maxValue = 64,
            .step = 1,
            .value = *fixedWorkspaceCount,
            .scale = scale,
            .width = 170.0F * scale,
            .onValueCommitted = [this, name = output.name](int value) {
              setOutputInt(name, "workspaces", value);
            },
        }));
      }
      workspacesControl->addChild(std::move(workspaceRow));
    }
    addRow("Workspaces", std::move(workspacesControl));

    if (namedWorkspaces == nullptr && !fixedWorkspaceCount.has_value()) {
      auto minWorkspacesRow = ui::row({
          .align = FlexAlign::Center,
          .gap = Style::spaceXs * scale,
      });
      minWorkspacesRow->addChild(ui::stepper({
          .minValue = 1,
          .maxValue = 64,
          .step = 1,
          .value = std::clamp(outputInt(output.name, "min_workspaces").value_or(1), 1, 64),
          .scale = scale,
          .width = 170.0F * scale,
          .onValueCommitted = [this, name = output.name](int value) {
            if (value <= 1) {
              (void)m_store.remove(outputPath(name, "min_workspaces"));
              m_applyNotice.clear();
              m_applyNoticeError = false;
              requestRebuild();
            } else {
              setOutputInt(name, "min_workspaces", value);
            }
          },
      }));
      addRow("Min workspaces", std::move(minWorkspacesRow));
    }

    // VRR policy.
    const std::string effectiveVrr = outputString(output.name, "vrr").value_or("");
    std::size_t vrrIndex = 0;
    if (effectiveVrr == "disabled") {
      vrrIndex = 1;
    } else if (effectiveVrr == "always") {
      vrrIndex = 2;
    } else if (effectiveVrr == "fullscreen") {
      vrrIndex = 3;
    }
    auto vrr = ui::segmented({
        .options = std::vector<ui::SegmentedOption>{
            {.label = "Default"},
            {.label = "Disabled"},
            {.label = "Always"},
            {.label = "Fullscreen"},
        },
        .selectedIndex = vrrIndex,
        .fontSize = Style::fontSizeCaption * scale,
        .scale = scale,
        .compact = true,
        .width = 320.0F * scale,
        .onChange = [this, name = output.name](std::size_t index) {
          static constexpr std::string_view kValues[] = {"", "disabled", "always", "fullscreen"};
          setOutputString(name, "vrr", index < 4 ? kValues[index] : "");
        },
    });
    addRow("VRR", std::move(vrr));

    if (m_showAdvanced) {
      const std::string effectiveHdr = outputString(output.name, "hdr").value_or("");
      std::size_t hdrIndex = 0;
      if (effectiveHdr == "off") {
        hdrIndex = 1;
      } else if (effectiveHdr == "on") {
        hdrIndex = 2;
      } else if (effectiveHdr == "auto") {
        hdrIndex = 3;
      } else if (effectiveHdr == "fullscreen") {
        hdrIndex = 4;
      }
      auto hdr = ui::segmented({
          .options = std::vector<ui::SegmentedOption>{
              {.label = "Default"},
              {.label = "Off"},
              {.label = "On"},
              {.label = "Auto"},
              {.label = "Fullscreen"},
          },
          .selectedIndex = hdrIndex,
          .fontSize = Style::fontSizeCaption * scale,
          .scale = scale,
          .compact = true,
          .width = 360.0F * scale,
          .onChange = [this, name = output.name](std::size_t index) {
            static constexpr std::string_view kValues[] = {"", "off", "on", "auto", "fullscreen"};
            setOutputString(name, "hdr", index < 5 ? kValues[index] : "");
          },
      });
      addRow("HDR", std::move(hdr));

      const int effectiveBitDepth = outputInt(output.name, "bit_depth").value_or(0);
      auto bitDepth = ui::segmented({
          .options = std::vector<ui::SegmentedOption>{
              {.label = "Default"},
              {.label = "8-bit"},
              {.label = "10-bit"},
          },
          .selectedIndex = effectiveBitDepth == 8 ? 1 : effectiveBitDepth == 10 ? 2 : 0,
          .fontSize = Style::fontSizeCaption * scale,
          .scale = scale,
          .compact = true,
          .width = 260.0F * scale,
          .onChange = [this, name = output.name](std::size_t index) {
            if (index == 0) {
              (void)m_store.remove(outputPath(name, "bit_depth"));
              requestRebuild();
            } else {
              setOutputInt(name, "bit_depth", index == 1 ? 8 : 10);
            }
          },
      });
      addRow("Bit depth", std::move(bitDepth));

      auto advancedToggles = ui::row({
          .align = FlexAlign::Center,
          .wrap = true,
          .gap = Style::spaceMd * scale,
      });
      advancedToggles->addChild(makeLabel(
          "Direct scanout", Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
      advancedToggles->addChild(ui::toggle({
          .checked = outputBool(output.name, "direct_scanout", true),
          .scale = scale,
          .onChange = [this, name = output.name](bool value) { setOutputBool(name, "direct_scanout", value); },
      }));
      advancedToggles->addChild(makeLabel(
          "Tearing", Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
      advancedToggles->addChild(ui::toggle({
          .checked = outputBool(output.name, "tearing", false),
          .scale = scale,
          .onChange = [this, name = output.name](bool value) { setOutputBool(name, "tearing", value); },
      }));
      advancedToggles->addChild(makeLabel(
          "Focus at startup", Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
      advancedToggles->addChild(ui::toggle({
          .checked = outputBool(output.name, "focus_at_startup", false),
          .scale = scale,
          .onChange = [this, name = output.name](bool value) { setOutputBool(name, "focus_at_startup", value); },
      }));
      addRow("Advanced", std::move(advancedToggles));
    }

    page->addChild(std::move(card));
  }

  addFooter();
  (void)renderer;
  return page;
}

std::unique_ptr<Node> SettingsWindow::buildAdvancedPage(Renderer& renderer, float scale) {
  auto page = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceMd * scale,
  });

  addGeneralNotice(*page, scale);

  page->addChild(buildPageHero(
      "sparkles", "Advanced",
      "Browse the installed Umbriel schema. Safe scalar options are editable and staged through the managed "
      "file; keys owned by dedicated pages, file-managed lists, and unsupported types stay read-only with a "
      "reason. Sections load effective values only when expanded.",
      scale
  ));

  const std::string query = m_searchQuery;
  const bool searchActive = !query.empty();

  struct AdvancedSection {
    std::string name;
    std::vector<const schema::Option*> leaves;
    std::vector<const schema::Option*> placeholders;
    std::size_t placeholderCount = 0;
    std::string placeholderReason;
  };

  std::vector<AdvancedSection> sections;
  std::unordered_map<std::string, std::size_t> sectionIndex;
  for (const schema::Option& option : m_schema.options) {
    const std::string name = schemaSectionName(option.path);
    if (name.empty()) {
      continue;
    }
    const auto [position, inserted] = sectionIndex.try_emplace(name, sections.size());
    if (inserted) {
      sections.push_back({.name = name});
    }
    if (schema::isContainer(option.kind)) {
      continue;
    }
    AdvancedSection& section = sections[position->second];
    if (schema::isPlaceholderPath(option.path)) {
      section.placeholders.push_back(&option);
      ++section.placeholderCount;
      section.placeholderReason = schema_meta::readOnlyReason(option.path, option.kind).value_or("File-managed");
    } else {
      section.leaves.push_back(&option);
    }
  }
  const schema_meta::SchemaCounts counts = schema_meta::schemaCounts(m_schema);

  const auto modified = [this](std::string_view path) {
    return m_store.contains(path) || m_advancedBaseline.contains(std::string(path));
  };

  struct SectionView {
    const AdvancedSection* section = nullptr;
    std::vector<const schema::Option*> candidates;
    std::vector<const schema::Option*> matchingPlaceholders;
    std::size_t managed = 0;
    bool allReadOnly = true;
    bool visible = false;
    bool expanded = false;
  };

  std::vector<SectionView> views;
  std::size_t matchingRowCount = 0;
  std::size_t managedCount = 0;
  for (const AdvancedSection& section : sections) {
    SectionView view{.section = &section};
    for (const schema::Option* option : section.leaves) {
      if (m_store.contains(option->path)) {
        ++view.managed;
        ++managedCount;
      }
      if (m_advancedModifiedOnly && !modified(option->path)) {
        continue;
      }
      if (searchActive) {
        if (!schema_meta::matchesAdvancedQuery(query, section.name, *option)) {
          continue;
        }
      } else if (!m_advancedModifiedOnly && !m_advancedShowAll
                 && !schema_meta::ownerPage(option->path).empty()) {
        continue;
      }
      view.candidates.push_back(option);
      if (!schema_meta::readOnlyReason(option->path, option->kind).has_value()) {
        view.allReadOnly = false;
      }
    }

    if (searchActive) {
      if (!m_advancedModifiedOnly) {
        for (const schema::Option* placeholder : section.placeholders) {
          if (schema_meta::matchesAdvancedQuery(query, section.name, *placeholder)) {
            view.matchingPlaceholders.push_back(placeholder);
          }
        }
      }
      view.visible = !view.candidates.empty() || !view.matchingPlaceholders.empty();
    } else if (!m_advancedModifiedOnly) {
      view.matchingPlaceholders = section.placeholders;
      if (view.candidates.empty()) {
        const bool ownedSection = !schema_meta::ownerPage(section.name).empty();
        view.visible = section.placeholderCount > 0 && (m_advancedShowAll || !ownedSection);
      } else {
        view.visible = true;
      }
    } else {
      view.visible = !view.candidates.empty();
    }

    if (!view.visible) {
      continue;
    }
    view.expanded = m_advancedExpanded.contains(section.name) || searchActive || m_advancedModifiedOnly;
    matchingRowCount += view.candidates.size();
    views.push_back(std::move(view));
  }

  const std::string schemaLabel = m_schemaError.empty()
      ? (m_schema.version.empty() ? std::string("Loaded") : m_schema.version
            + (m_schema.revision.empty() ? std::string{} : " · " + m_schema.revision))
      : std::string("Unavailable");
  Flex* status = addSection(*page, "Status", scale);
  addStatusRow(*status, "Schema", schemaLabel, scale, true);
  addStatusRow(*status, "Schema options", std::to_string(counts.totalOptions), scale);
  addStatusRow(*status, "Editable leaves", std::to_string(counts.editableLeaves), scale);
  addStatusRow(*status, "Read-only leaves", std::to_string(counts.readOnlyLeaves), scale);
  addStatusRow(*status, "File-managed paths", std::to_string(counts.fileManagedPaths), scale);
  addStatusRow(*status, "Sections", std::to_string(counts.sections), scale);
  addStatusRow(*status, "Matching rows", std::to_string(matchingRowCount), scale);
  addStatusRow(*status, "Managed", std::to_string(managedCount), scale);
  auto statusActions = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  statusActions->addChild(ui::spacer());
  statusActions->addChild(ui::button({
      .text = "Refresh",
      .fontSize = Style::fontSizeCaption * scale,
      .variant = ButtonVariant::Outline,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() {
        clearAdvancedCaches();
        loadSchema();
        requestRebuild();
      },
  }));
  status->addChild(std::move(statusActions));
  status->addChild(makeLabel(
      "Dedicated-page keys are hidden by default. Use the filter row to show them or to review modified "
      "values only.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  auto advancedFilters = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  advancedFilters->addChild(makeLabel(
      "Show dedicated-page keys", Style::fontSizeCaption * scale,
      colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  advancedFilters->addChild(ui::toggle({
      .checked = m_advancedShowAll,
      .scale = scale,
      .onChange =
          [this](bool value) {
            m_advancedShowAll = value;
            requestRebuild();
          },
  }));
  advancedFilters->addChild(ui::spacer());
  advancedFilters->addChild(makeLabel(
      "Modified only", Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  advancedFilters->addChild(ui::toggle({
      .checked = m_advancedModifiedOnly,
      .scale = scale,
      .onChange =
          [this](bool value) {
            m_advancedModifiedOnly = value;
            requestRebuild();
          },
  }));
  page->addChild(std::move(advancedFilters));

  std::vector<TabDefinition> advancedTabs{
      {.id = "all", .label = "All"},
      {.id = "animation", .label = "Animation"},
      {.id = "effects", .label = "Effects & theme"},
      {.id = "rules", .label = "Rules"},
      {.id = "system", .label = "System"},
      {.id = "other", .label = "Other"},
  };
  std::vector<std::string> advancedPillIds;
  advancedPillIds.reserve(advancedTabs.size());
  for (const TabDefinition& tab : advancedTabs) {
    advancedPillIds.push_back(tab.id);
  }
  const std::size_t advancedPillIndex = selectedTabIndex(Page::Advanced, advancedPillIds);
  const std::string advancedTab = advancedPillIds[advancedPillIndex];
  const bool advancedTabFilter = !searchActive && advancedTab != "all";
  if (!searchActive) {
    page->addChild(buildPillRow(advancedTabs, advancedTab, scale, [this](std::string id) {
      selectTab(Page::Advanced, std::move(id));
    }));
  }

  if (!m_schemaError.empty()) {
    auto notice = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * scale,
        .padding = Style::spaceMd * scale,
        .fill = colorSpecFromRole(ColorRole::ErrorContainer, 0.55F),
        .radius = Style::scaledRadiusMd(scale),
        .border = colorSpecFromRole(ColorRole::Error, 0.55F),
        .borderWidth = Style::borderWidth,
    });
    notice->addChild(makeLabel(
        "Schema unavailable", Style::fontSizeBody * scale,
        colorSpecFromRole(ColorRole::OnErrorContainer), FontWeight::Bold
    ));
    notice->addChild(makeLabel(
        m_schemaError, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnErrorContainer)
    ));
    page->addChild(std::move(notice));
  }

  const auto storeValueFor = [this](std::string_view path) -> std::optional<nlohmann::json> {
    if (const toml::node* node = m_store.get(path); node != nullptr) {
      nlohmann::json value = schema_values::tomlToJson(*node);
      if (!value.is_null()) {
        return value;
      }
    }
    return std::nullopt;
  };
  const auto baselineValueFor = [this](std::string_view path) -> std::optional<nlohmann::json> {
    const auto found = m_advancedBaseline.find(std::string(path));
    return found == m_advancedBaseline.end() ? std::nullopt : std::optional<nlohmann::json>(found->second);
  };
  const auto formatResolution = [](const schema_values::Resolution& resolution, bool effectiveOk,
                                   std::string_view unit) {
    if (!resolution.hasValue) {
      return effectiveOk ? std::string("Unset") : std::string("Unavailable");
    }
    const nlohmann::json& value = resolution.value;
    if (value.is_string()) {
      return value.get<std::string>();
    }
    if (value.is_boolean()) {
      return value.get<bool>() ? std::string("On") : std::string("Off");
    }
    if (value.is_array()) {
      std::string text;
      for (const nlohmann::json& item : value) {
        if (!text.empty()) {
          text += ", ";
        }
        text += item.is_string() ? item.get<std::string>() : item.dump();
      }
      return text.empty() ? std::string("Empty") : text;
    }
    std::string text = value.dump();
    if (!unit.empty()) {
      text += " ";
      text += unit;
    }
    return text;
  };


  const auto clearNotice = [this]() {
    m_applyNotice.clear();
    m_applyNoticeError = false;
  };
  const auto stageValue = [this, clearNotice](std::string_view path, const nlohmann::json& value) {
    if (!m_store.loaded()) {
      return;
    }
    if (value.is_boolean()) {
      m_store.setBool(path, value.get<bool>());
    } else if (value.is_number_integer()) {
      m_store.setInt(path, value.get<int>());
    } else if (value.is_number()) {
      m_store.setDouble(path, value.get<double>());
    } else if (value.is_string()) {
      m_store.setString(path, value.get<std::string>());
    }
    clearNotice();
    requestRebuild();
  };
  const auto formatNumber = [](double value) {
    std::string text = std::format("{:.3F}", value);
    while (!text.empty() && text.back() == '0') {
      text.pop_back();
    }
    if (!text.empty() && text.back() == '.') {
      text.pop_back();
    }
    return text;
  };

  const std::unordered_map<std::string, nlohmann::json> emptyEffective;
  const auto addAdvancedRow = [&](Flex& body, const schema::Option& option,
                                  const std::unordered_map<std::string, nlohmann::json>& effective,
                                  bool effectiveOk) {
    const schema_meta::FieldMeta meta = schema_meta::fieldMeta(option.path);
    const schema_values::Resolution resolution = schema_values::resolveOrigin(
        option, storeValueFor(option.path), baselineValueFor(option.path), effective
    );
    const std::optional<std::string> reason = schema_meta::readOnlyReason(option.path, option.kind);
    const bool canReset = m_store.contains(option.path);

    auto row = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * scale,
        .paddingV = Style::spaceSm * scale,
        .fillWidth = true,
    });
    auto titleRow = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * scale,
        .fillWidth = true,
    });
    titleRow->addChild(makeLabel(
        meta.label.empty() ? option.path : meta.label, Style::fontSizeBody * scale,
        colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
    ));
    addOriginBadges(*titleRow, resolution, scale);
    titleRow->addChild(ui::spacer());
    if (canReset) {
      titleRow->addChild(ui::button({
          .text = "Reset",
          .fontSize = Style::fontSizeMini * scale,
          .variant = ButtonVariant::Ghost,
          .minHeight = Style::controlHeightSm * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick =
              [this, clearNotice, path = option.path]() {
                (void)m_store.remove(path);
                clearNotice();
                requestRebuild();
              },
      }));
    }

    const bool inlineBool = !reason.has_value() && isInlineBoolOption(option);
    std::unique_ptr<Node> control;
    if (!reason.has_value()) {
      schema_form::Context context{
          .option = option,
          .value = resolution.hasValue ? &resolution.value : nullptr,
          .hasValue = resolution.hasValue,
          .managed = m_store.contains(option.path),
          .enabled = effectiveOk && m_store.loaded(),
          .scale = scale,
          .unit = meta.unit,
          .defaultLabel = "Default",
          .stage = [stageValue, path = option.path](const nlohmann::json& value) {
            stageValue(path, value);
          },
          .clear =
              [this, clearNotice, path = option.path]() {
                (void)m_store.remove(path);
                clearNotice();
                requestRebuild();
              },
      };
      control = schema_form::buildControl(context);
      if (inlineBool) {
        titleRow->addChild(std::move(control));
      }
    }
    row->addChild(std::move(titleRow));

    std::string caption = option.path + "  ·  " + std::string(schema::kindName(option.kind));
    if (option.min.has_value() && option.max.has_value()) {
      caption += "  ·  range " + formatNumber(*option.min) + ".." + formatNumber(*option.max);
    }
    if (option.hasDefault) {
      caption += "  ·  default " + option.defaultValue.dump();
    }
    if (!option.format.empty()) {
      caption += "  ·  format " + option.format;
    }
    row->addChild(makeLabel(
        caption, Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    if (!meta.description.empty()) {
      row->addChild(makeLabel(
          meta.description, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
    }

    if (reason.has_value()) {
      row->addChild(makeLabel(
          formatResolution(resolution, effectiveOk, meta.unit), Style::fontSizeBody * scale,
          colorSpecFromRole(ColorRole::OnSurface)
      ));
      row->addChild(makeLabel(
          *reason, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
    } else {
      if (!inlineBool) {
        control->setFlexGrow(1.0F);
        auto controlRow = ui::row({
            .align = FlexAlign::Center,
            .gap = Style::spaceSm * scale,
            .fillWidth = true,
        });
        controlRow->addChild(std::move(control));
        row->addChild(std::move(controlRow));
      }
      if (!effectiveOk) {
        row->addChild(makeLabel(
            "Effective values unavailable; editing is disabled.", Style::fontSizeMini * scale,
            colorSpecFromRole(ColorRole::OnSurfaceVariant)
        ));
      }
    }

    body.addChild(std::move(row));
    body.addChild(ui::separator({}));
  };

  std::vector<const SectionView*> tabViews;
  tabViews.reserve(views.size());
  for (const SectionView& view : views) {
    if (advancedTabFilter && schema_meta::advancedTabId(view.section->name) != advancedTab) {
      continue;
    }
    tabViews.push_back(&view);
  }

  for (const SectionView* viewPtr : tabViews) {
    const SectionView& view = *viewPtr;
    const AdvancedSection& section = *view.section;

    auto card = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceSm * scale,
        .configure =
            [scale](Flex& flex) {
              flex.setCardStyle(scale, 0.42F);
              flex.setPadding(Style::cardPadding * scale);
            },
    });

    auto collapsible = std::make_unique<Collapsible>();
    collapsible->setScale(scale);
    collapsible->setHeaderPadding(Style::spaceXs, 0.0F);
    collapsible->setOnToggle(
        [this, name = section.name](bool expanded) {
          if (expanded) {
            m_advancedExpanded.insert(name);
          } else {
            m_advancedExpanded.erase(name);
          }
          requestRebuild();
        }
    );

    auto header = ui::row({
        .align = FlexAlign::Center,
        .wrap = true,
        .gap = Style::spaceXs * scale,
        .fillWidth = true,
    });
    header->addChild(makeLabel(
        schema_meta::sectionTitle(section.name), Style::fontSizeBody * scale,
        colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
    ));
    if (!section.leaves.empty()) {
      std::string leafCount = std::to_string(section.leaves.size());
      if (view.candidates.size() != section.leaves.size()) {
        leafCount = std::format("{} / {}", view.candidates.size(), leafCount);
      }
      header->addChild(makeBadge(
          leafCount + (section.leaves.size() == 1 ? " leaf" : " leaves"),
          colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.55F),
          colorSpecFromRole(ColorRole::OnSurfaceVariant), scale
      ));
    }
    if (view.managed > 0) {
      header->addChild(makeBadge(
          std::format("{} managed", view.managed), colorSpecFromRole(ColorRole::Primary, 0.16F),
          colorSpecFromRole(ColorRole::Primary), scale
      ));
    }
    if (view.allReadOnly && (!view.candidates.empty() || section.leaves.empty())) {
      header->addChild(makeBadge(
          "Read-only", colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.55F),
          colorSpecFromRole(ColorRole::OnSurfaceVariant), scale
      ));
    }
    header->addChild(ui::spacer());
    if (section.placeholderCount > 0) {
      header->addChild(makeLabel(
          std::format("{} file-managed", section.placeholderCount), Style::fontSizeMini * scale,
          colorSpecFromRole(ColorRole::OnSurfaceVariant)
      ));
    }
    collapsible->setHeader(std::move(header));

    if (!view.expanded) {
      collapsible->setBody(ui::column({}));
    } else {
      auto body = ui::column({
          .align = FlexAlign::Stretch,
          .gap = Style::spaceSm * scale,
          .configure =
              [scale](Flex& flex) { flex.setPadding(Style::spaceSm * scale, 0.0F, 0.0F, 0.0F); },
      });

      bool effectiveOk = true;
      const std::unordered_map<std::string, nlohmann::json>* effective = &emptyEffective;
      std::string sectionError;
      const bool fileOnlySection = section.name == "include";
      if (!view.candidates.empty() && !fileOnlySection) {
        loadAdvancedSection(section.name);
        if (const auto found = m_advancedSnapshots.find(section.name);
            found != m_advancedSnapshots.end()) {
          effective = &found->second.values;
        } else if (const auto error = m_advancedErrors.find(section.name);
                   error != m_advancedErrors.end()) {
          sectionError = error->second;
          effectiveOk = false;
        } else {
          effectiveOk = false;
        }
      } else if (fileOnlySection) {
        effectiveOk = false;
      }

      if (fileOnlySection) {
        body->addChild(makeLabel(
            "File-managed; values are not exposed by Umbriel.", Style::fontSizeCaption * scale,
            colorSpecFromRole(ColorRole::OnSurfaceVariant)
        ));
      } else if (!sectionError.empty()) {
        body->addChild(makeLabel(
            sectionError, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Error)
        ));
      }
      for (const schema::Option* option : view.candidates) {
        addAdvancedRow(*body, *option, *effective, effectiveOk);
      }
      if (searchActive) {
        if (!view.matchingPlaceholders.empty()) {
          constexpr std::size_t kMaxPlaceholderRows = 8;
          auto summary = ui::column({
              .align = FlexAlign::Stretch,
              .gap = Style::spaceXs * scale,
              .paddingV = Style::spaceXs * scale,
              .fillWidth = true,
          });
          summary->addChild(makeLabel(
              std::format("{} matching file-managed {}", view.matchingPlaceholders.size(),
                          view.matchingPlaceholders.size() == 1 ? "path" : "paths"),
              Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
          ));
          const std::size_t shown = std::min(view.matchingPlaceholders.size(), kMaxPlaceholderRows);
          for (std::size_t i = 0; i < shown; ++i) {
            summary->addChild(makeLabel(
                view.matchingPlaceholders[i]->path, Style::fontSizeMini * scale,
                colorSpecFromRole(ColorRole::OnSurfaceVariant)
            ));
          }
          if (view.matchingPlaceholders.size() > shown) {
            summary->addChild(makeLabel(
                std::format("{} more…", view.matchingPlaceholders.size() - shown),
                Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
            ));
          }
          body->addChild(std::move(summary));
        }
      } else if (section.placeholderCount > 0) {
        auto summary = ui::row({
            .align = FlexAlign::Center,
            .wrap = true,
            .gap = Style::spaceSm * scale,
            .paddingV = Style::spaceXs * scale,
            .fillWidth = true,
        });
        summary->addChild(makeLabel(
            std::format("{} file-managed {}", section.placeholderCount,
                        section.placeholderCount == 1 ? "entry" : "entries"),
            Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
        ));
        summary->addChild(ui::spacer());
        std::string placeholderReason = section.placeholderReason;
        if (placeholderReason == "Unsupported type") {
          placeholderReason = "File-managed";
        }
        if (!placeholderReason.empty()) {
          summary->addChild(makeLabel(
              placeholderReason, Style::fontSizeCaption * scale,
              colorSpecFromRole(ColorRole::OnSurfaceVariant)
          ));
        }
        body->addChild(std::move(summary));
      }
      collapsible->setBody(std::move(body));
    }

    collapsible->setExpandedImmediate(view.expanded);
    card->addChild(std::move(collapsible));
    page->addChild(std::move(card));
  }

  if (tabViews.empty()) {
    Flex* empty = addSection(*page, "No schema settings", scale);
    std::string emptyMessage;
    if (advancedTabFilter) {
      std::string tabLabel = advancedTab;
      for (const TabDefinition& tab : advancedTabs) {
        if (tab.id == advancedTab) {
          tabLabel = tab.label;
          break;
        }
      }
      emptyMessage = m_advancedModifiedOnly
          ? "No modified keys in the \"" + tabLabel + "\" tab."
          : "No \"" + tabLabel + "\" sections are visible with the current filters.";
    } else if (m_advancedModifiedOnly) {
      emptyMessage = query.empty() ? "No modified keys."
                                   : "No modified keys match \"" + query + "\".";
    } else if (!query.empty()) {
      emptyMessage = "No schema options match \"" + query + "\".";
    } else {
      emptyMessage = "No schema options are available for Advanced.";
    }
    empty->addChild(makeLabel(
        emptyMessage, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
  }

  Flex* integration = addSection(*page, "Apply", scale);
  addStatusRow(*integration, "Unapplied edits", hasPendingChanges() ? "Yes" : "No", scale);
  integration->addChild(makeLabel(
      "Advanced has no page-wide reset. Reset individual managed rows; dedicated-page, file-managed, and "
      "unsupported values stay read-only with a reason.",
      Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  auto actions = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  actions->addChild(ui::spacer());
  actions->addChild(ui::button({
      .text = "Discard",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges(),
      .variant = ButtonVariant::Ghost,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceSm * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { discardChanges(); },
  }));
  actions->addChild(ui::button({
      .text = "Apply",
      .fontSize = Style::fontSizeCaption * scale,
      .enabled = hasPendingChanges() && m_store.loaded(),
      .variant = ButtonVariant::Primary,
      .minHeight = Style::controlHeightSm * scale,
      .paddingV = Style::spaceXs * scale,
      .paddingH = Style::spaceMd * scale,
      .radius = Style::scaledRadiusMd(scale),
      .onClick = [this]() { applyChanges(); },
  }));
  integration->addChild(std::move(actions));

  (void)renderer;
  return page;
}

std::unique_ptr<Node> SettingsWindow::buildSearchResults(float scale) {
  auto page = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceMd * scale,
  });

  page->addChild(makeLabel(
      "Search results", Style::fontSizeHeader * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
  ));
  page->addChild(makeLabel(
      "Showing pages that match \"" + m_searchQuery + "\".", Style::fontSizeCaption * scale,
      colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  std::size_t matches = 0;
  for (const Page entry : allPages()) {
    const PageInfo& info = pageInfo(entry);
    if (!pageMatchesSearch(info)) {
      continue;
    }
    ++matches;
    auto card = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceXs * scale,
        .configure =
            [scale](Flex& flex) {
              flex.setCardStyle(scale, 0.38F);
              flex.setPadding(Style::spaceMd * scale);
            },
    });
    auto row = ui::row({
        .align = FlexAlign::Center,
        .gap = Style::spaceSm * scale,
        .fillWidth = true,
    });
    row->addChild(ui::glyph({
        .glyph = std::string(info.glyph),
        .glyphSize = Style::fontSizeTitle * scale,
        .color = colorSpecFromRole(ColorRole::Primary),
    }));
    row->addChild(makeLabel(
        info.title, Style::fontSizeTitle * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
    ));
    row->addChild(ui::spacer());
    row->addChild(makeBadge(
        std::string(info.milestone), colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.65F),
        colorSpecFromRole(ColorRole::OnSurfaceVariant), scale
    ));
    card->addChild(std::move(row));
    card->addChild(makeLabel(
        info.description, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    auto open = ui::button({
        .text = "Open " + std::string(info.title),
        .fontSize = Style::fontSizeCaption * scale,
        .variant = ButtonVariant::Secondary,
        .minHeight = Style::controlHeightSm * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceSm * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = [this, entry]() { selectPage(entry, true); },
    });
    card->addChild(std::move(open));
    page->addChild(std::move(card));
  }

  if (matches == 0) {
    page->addChild(makeLabel(
        "No settings found. Try a different page name or config key.", Style::fontSizeBody * scale,
        colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
  }
  return page;
}

bool SettingsWindow::onPointerEvent(const PointerEvent& event) {
  if (m_surface == nullptr) {
    return false;
  }

  const wl_surface* const surface = m_surface->wlSurface();
  const bool onThis = event.surface != nullptr && event.surface == surface;

  switch (event.type) {
  case PointerEvent::Type::Enter:
    if (onThis) {
      m_pointerInside = true;
      m_inputDispatcher.pointerEnter(static_cast<float>(event.sx), static_cast<float>(event.sy), event.serial);
    }
    break;
  case PointerEvent::Type::Leave:
    if (onThis) {
      m_pointerInside = false;
      m_inputDispatcher.pointerLeave();
    }
    break;
  case PointerEvent::Type::Motion:
    if (onThis || m_pointerInside) {
      m_pointerInside = true;
      m_inputDispatcher.pointerMotion(static_cast<float>(event.sx), static_cast<float>(event.sy), event.serial);
    }
    break;
  case PointerEvent::Type::Button:
    if (onThis || m_pointerInside) {
      m_pointerInside = true;
      m_inputDispatcher.pointerMotion(static_cast<float>(event.sx), static_cast<float>(event.sy), event.serial);
      (void)m_inputDispatcher.pointerButton(
          static_cast<float>(event.sx), static_cast<float>(event.sy), event.button, event.pressed, event.serial,
          event.time, event.touch
      );
    }
    break;
  case PointerEvent::Type::Axis:
    if (m_pointerInside) {
      (void)m_inputDispatcher.pointerAxis(
          static_cast<float>(event.sx), static_cast<float>(event.sy), event.axis, event.axisSource, event.axisValue,
          event.axisDiscrete, event.axisValue120, event.axisLines
      );
    }
    break;
  }

  return onThis || m_pointerInside;
}

void SettingsWindow::onKeyboardEvent(const KeyboardEvent& event) {
  if (m_surface == nullptr) {
    return;
  }
  if (m_keybindRecordingCount == 0 && event.pressed && !event.preedit && event.sym == XKB_KEY_Escape) {
    close();
    return;
  }
  if (m_keybindRecordingCount == 0 && event.pressed && !event.preedit
      && (event.modifiers & KeyMod::Ctrl) != 0 && (event.sym == XKB_KEY_r || event.sym == XKB_KEY_R)) {
    reloadConfiguration();
    return;
  }
  if (m_keybindRecordingCount == 0 && event.pressed && !event.preedit
      && (event.modifiers & KeyMod::Ctrl) != 0 && (event.sym == XKB_KEY_f || event.sym == XKB_KEY_F)) {
    if (m_searchInput != nullptr) {
      m_inputDispatcher.setFocus(m_searchInput->inputArea());
    }
    return;
  }
  m_inputDispatcher.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
}
