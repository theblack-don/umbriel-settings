#include "app/window.h"

#include "app/shortcuts_inhibit.h"
#include "core/apply.h"
#include "core/log.h"
#include "render/core/renderer.h"
#include "render/render_context.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/segmented.h"
#include "ui/controls/separator.h"
#include "ui/controls/toggle.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "core/input/key_modifiers.h"
#include "util/string_utils.h"
#include "wayland/toplevel_surface.h"
#include "wayland/wayland_connection.h"
#include "wayland/wayland_seat.h"

#include <xkbcommon/xkbcommon-keysyms.h>

#include <linux/input-event-codes.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>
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
  constexpr float kCanvasWidth = 600.0F;
  constexpr float kCanvasHeight = 250.0F;
  constexpr float kCanvasPadding = 24.0F;
  constexpr float kSnapDistance = 16.0F;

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
  }
  return kOverview;
}

const std::array<SettingsWindow::Page, 10>& SettingsWindow::allPages() {
  static constexpr std::array<Page, 10> kPages{
      Page::Overview,
      Page::General,
      Page::Appearance,
      Page::Displays,
      Page::Input,
      Page::Keybinds,
      Page::Icons,
      Page::Cursors,
      Page::DefaultApps,
      Page::Advanced,
  };
  return kPages;
}

SettingsWindow::Page SettingsWindow::pageFromId(std::string_view id) {
  for (const Page page : allPages()) {
    if (StringUtils::equalsInsensitive(pageInfo(page).title, id)) {
      return page;
    }
  }
  return Page::Overview;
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
  m_pageContainer = nullptr;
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
  m_pageContainer = nullptr;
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
  }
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
      "M2 PREVIEW", colorSpecFromRole(ColorRole::Primary, 0.16F), colorSpecFromRole(ColorRole::Primary), scale
  ));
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

  filters->addChild(ui::input({
      .out = &m_searchInput,
      .value = m_searchQuery,
      .placeholder = m_activePage == Page::Keybinds ? "Search keybinds…" : "Search settings…",
      .fontSize = Style::fontSizeBody * scale,
      .controlHeight = Style::controlHeight * scale,
      .horizontalPadding = Style::spaceSm * scale,
      .clearButtonEnabled = true,
      .width = 330.0F * scale,
      .height = Style::controlHeight * scale,
      .onChange =
          [this](const std::string& value) {
            m_searchQuery = value;
            m_focusSearchOnRebuild = true;
            m_surface->requestLayout();
            requestRebuild();
          },
  }));

  filters->addChild(ui::spacer());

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
      .enabled = m_store.dirty(),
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
      .enabled = m_store.dirty() && m_store.loaded(),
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

  const bool filteringKeybinds = m_activePage == Page::Keybinds && !m_searchQuery.empty();
  std::size_t visible = 0;
  for (const Page page : allPages()) {
    const PageInfo& info = pageInfo(page);
    if (!filteringKeybinds && !pageMatchesSearch(info)) {
      continue;
    }
    ++visible;
    const bool selected = (m_searchQuery.empty() || m_activePage == Page::Keybinds) && m_activePage == page;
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
      m_store.dirty() ? "Unapplied edits — review and Apply." : "Changes validate before writing.",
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

void SettingsWindow::selectPage(Page page, bool clearSearch) {
  m_activePage = page;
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
      .configure = [](ScrollView& view) {
        view.clearFill();
        view.clearBorder();
      },
  });

  auto* content = scroll->content();
  m_pageContainer = content;
  content->setDirection(FlexDirection::Vertical);
  content->setAlign(FlexAlign::Stretch);
  content->setGap(Style::spaceMd * scale);

  if (m_activePage == Page::Keybinds) {
    // The search field filters rows while the Keybinds page is active. Other
    // pages keep the existing global page search.
    content->addChild(buildKeybindsPage(renderer, scale));
  } else if (!m_searchQuery.empty()) {
    content->addChild(buildSearchResults(scale));
  } else if (m_activePage == Page::Overview) {
    content->addChild(buildOverview(renderer, scale));
  } else if (m_activePage == Page::General) {
    content->addChild(buildGeneralPage(renderer, scale));
  } else if (m_activePage == Page::Displays) {
    content->addChild(buildDisplaysPage(renderer, scale));
  } else {
    content->addChild(buildPlaceholderPage(renderer, scale));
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
      "Managed settings · M1", colorSpecFromRole(ColorRole::Primary, 0.16F), colorSpecFromRole(ColorRole::Primary), scale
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
  addMilestoneRow(*milestones, "M3", "Icons, Cursors, Default Apps", "Next", scale);
  addMilestoneRow(*milestones, "M4", "Appearance, Input, Layout, Advanced schema browser", "Planned", scale);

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

void SettingsWindow::discardChanges() {
  m_store.discard();
  m_applyNotice.clear();
  m_applyNoticeError = false;
  if (!m_store.loadError().empty()) {
    m_applyNotice = m_store.loadError();
    m_applyNoticeError = true;
  }
  reloadKeybinds();
  requestRebuild();
}

void SettingsWindow::applyChanges() {
  if (!m_store.loaded() || !m_store.dirty()) {
    return;
  }

  m_applyNotice.clear();
  m_applyNoticeError = false;
  const settings::ApplyResult result =
      settings::applyManagedSettings(m_state.configPath, m_state.managedPath, m_store.serialize());
  if (!result.ok) {
    m_applyNotice = result.error;
    m_applyNoticeError = true;
    kLog.warn("apply failed: {}", result.error);
    requestRebuild();
    return;
  }

  m_store.markSaved();
  m_state = umbriel::query(m_state.configPath);
  m_store.setPath(m_state.managedPath);
  if (!m_store.load(&m_storeError)) {
    m_applyNotice = m_storeError;
    m_applyNoticeError = true;
  } else {
    m_applyNotice = result.includeChanged
        ? "Applied. The optional include was added to config.toml."
        : "Applied and reloaded.";
    m_applyNoticeError = false;
  }
  m_keybindModKey = effectiveModKey().value_or("Super");
  reloadKeybinds();
  kLog.info("settings applied (includeChanged={})", result.includeChanged);
  requestRebuild();
}

void SettingsWindow::addGeneralNotice(Flex& parent, float scale) {
  if (m_applyNotice.empty()) {
    return;
  }
  auto notice = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceXs * scale,
      .padding = Style::spaceMd * scale,
      .fill = m_applyNoticeError ? colorSpecFromRole(ColorRole::ErrorContainer, 0.55F)
                                 : colorSpecFromRole(ColorRole::PrimaryContainer, 0.45F),
      .radius = Style::scaledRadiusMd(scale),
      .border = m_applyNoticeError ? colorSpecFromRole(ColorRole::Error, 0.55F)
                                   : colorSpecFromRole(ColorRole::Primary, 0.35F),
      .borderWidth = Style::borderWidth,
  });
  notice->addChild(makeLabel(
      m_applyNoticeError ? "Could not apply changes" : "Settings status",
      Style::fontSizeBody * scale,
      m_applyNoticeError ? colorSpecFromRole(ColorRole::OnErrorContainer)
                         : colorSpecFromRole(ColorRole::OnPrimaryContainer),
      FontWeight::Bold
  ));
  notice->addChild(makeLabel(
      m_applyNotice, Style::fontSizeCaption * scale,
      m_applyNoticeError ? colorSpecFromRole(ColorRole::OnErrorContainer)
                         : colorSpecFromRole(ColorRole::OnPrimaryContainer)
  ));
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

  auto hero = ui::column({
      .align = FlexAlign::Start,
      .gap = Style::spaceXs * scale,
      .configure =
          [scale](Flex& flex) {
            flex.setCardStyle(scale, 0.46F);
            flex.setPadding(Style::spaceLg * scale);
          },
  });
  auto heroRow = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
  });
  heroRow->addChild(ui::glyph({
      .glyph = "adjustments",
      .glyphSize = 30.0F * scale,
      .color = colorSpecFromRole(ColorRole::Primary),
  }));
  heroRow->addChild(makeLabel(
      "General", Style::fontSizeHeader * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
  ));
  heroRow->addChild(makeBadge(
      "Live · M1", colorSpecFromRole(ColorRole::Primary, 0.16F), colorSpecFromRole(ColorRole::Primary), scale
  ));
  hero->addChild(std::move(heroRow));
  hero->addChild(makeLabel(
      "Session defaults that Umbriel reads at startup or on reload. Changes are staged here, validated with "
      "`umbriel config validate`, then written to the managed override file.",
      Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  page->addChild(std::move(hero));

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
      *integration, "Unapplied edits", m_store.dirty() ? "Yes" : "No", scale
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
      .enabled = m_store.dirty(),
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
      .enabled = m_store.dirty() && m_store.loaded(),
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
  if (it == m_keybinds.bindings.end()) {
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

std::unique_ptr<Node> SettingsWindow::buildKeybindsPage(Renderer& renderer, float scale) {
  auto page = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceMd * scale,
  });

  addGeneralNotice(*page, scale);
  addKeybindNotice(*page, scale);

  auto hero = ui::column({
      .align = FlexAlign::Start,
      .gap = Style::spaceXs * scale,
      .configure =
          [scale](Flex& flex) {
            flex.setCardStyle(scale, 0.46F);
            flex.setPadding(Style::spaceLg * scale);
          },
  });
  auto heroRow = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
  });
  heroRow->addChild(ui::glyph({
      .glyph = "keyboard",
      .glyphSize = 30.0F * scale,
      .color = colorSpecFromRole(ColorRole::Primary),
  }));
  heroRow->addChild(makeLabel(
      "Keybinds", Style::fontSizeHeader * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
  ));
  heroRow->addChild(makeBadge(
      "Live · M2", colorSpecFromRole(ColorRole::Primary, 0.16F), colorSpecFromRole(ColorRole::Primary), scale
  ));
  hero->addChild(std::move(heroRow));
  hero->addChild(makeLabel(
      "Every active binding, read from `umbriel config get keybinds --json` — the merged result of "
      "config.toml and every include. Managed overrides are written to umbriel-settings.toml.",
      Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  page->addChild(std::move(hero));

  const bool searching = !m_searchQuery.empty();
  std::vector<const keybinds::Binding*> visibleBindings;
  visibleBindings.reserve(m_keybinds.bindings.size());
  for (const keybinds::Binding& binding : m_keybinds.bindings) {
    if (m_keybindManagedOnly && !binding.managed) {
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
  if (searching || m_keybindManagedOnly) {
    addStatusRow(
        *summary, "Showing",
        std::to_string(visibleBindings.size()) + " of " + std::to_string(m_keybinds.bindings.size()), scale
    );
  }
  addStatusRow(*summary, "Source", "umbriel config get keybinds --json", scale, true);
  summary->addChild(makeLabel(
      "Inherited chords come from config.toml or another include. Editing an inherited action creates a managed "
      "override; changing an inherited chord requires editing the file that owns that chord.",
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

  if (m_keybinds.bindings.empty()) {
    Flex* empty = addSection(*page, "No bindings", scale);
    empty->addChild(makeLabel(
        m_keybinds.error.empty() ? "No keybinds were returned by Umbriel." : m_keybinds.error,
        Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    return page;
  }

  if (visibleBindings.empty()) {
    Flex* empty = addSection(*page, "No matches", scale);
    std::string message;
    if (searching) {
      message = "No keybinds match \"" + m_searchQuery + "\".";
    } else {
      message = "No managed keybinds yet. Edit an inherited binding or add a new one, then press Apply.";
    }
    empty->addChild(makeLabel(message, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)));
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
    titleRow->addChild(makeBadge(
        binding.managed ? "Override" : "Inherited",
        binding.managed ? colorSpecFromRole(ColorRole::Primary, 0.16F)
                        : colorSpecFromRole(ColorRole::SurfaceContainerHighest, 0.65F),
        binding.managed ? colorSpecFromRole(ColorRole::Primary) : colorSpecFromRole(ColorRole::OnSurfaceVariant),
        scale
    ));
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

    if (m_editingKeybindChord == binding.chord) {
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

  auto hero = ui::column({
      .align = FlexAlign::Start,
      .gap = Style::spaceXs * scale,
      .configure =
          [scale](Flex& flex) {
            flex.setCardStyle(scale, 0.46F);
            flex.setPadding(Style::spaceLg * scale);
          },
  });
  auto heroRow = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
  });
  heroRow->addChild(ui::glyph({
      .glyph = "device-desktop",
      .glyphSize = 30.0F * scale,
      .color = colorSpecFromRole(ColorRole::Primary),
  }));
  heroRow->addChild(makeLabel(
      "Displays", Style::fontSizeHeader * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
  ));
  heroRow->addChild(makeBadge(
      "Live · M2", colorSpecFromRole(ColorRole::Primary, 0.16F), colorSpecFromRole(ColorRole::Primary), scale
  ));
  hero->addChild(std::move(heroRow));
  hero->addChild(makeLabel(
      "Output configuration is written to the managed settings file as [output.<connector>] overrides. "
      "Enable, mode, position, workspace inventory and minimum, scale, rotation, VRR, and advanced display "
      "fields are available below.",
      Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  page->addChild(std::move(hero));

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

  if (m_state.outputs.empty()) {
    Flex* empty = addSection(*page, "No outputs", scale);
    empty->addChild(makeLabel(
        "Umbriel did not report any outputs. Start the settings app inside an active Umbriel session, or "
        "press Refresh after connecting a display.",
        Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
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

  (void)renderer;
  return page;
}

std::unique_ptr<Node> SettingsWindow::buildPlaceholderPage(Renderer& renderer, float scale) {
  const PageInfo& info = pageInfo(m_activePage);
  auto page = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceMd * scale,
  });

  auto hero = ui::column({
      .align = FlexAlign::Start,
      .gap = Style::spaceSm * scale,
      .configure =
          [scale](Flex& flex) {
            flex.setCardStyle(scale, 0.46F);
            flex.setPadding(Style::spaceLg * scale);
          },
  });

  auto glyph = ui::glyph({
      .glyph = std::string(info.glyph),
      .glyphSize = 38.0F * scale,
      .color = colorSpecFromRole(ColorRole::Primary),
  });
  hero->addChild(std::move(glyph));
  hero->addChild(makeLabel(
      info.title, Style::fontSizeHeader * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
  ));
  hero->addChild(makeLabel(
      info.description, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  hero->addChild(makeBadge(
      "Planned · " + std::string(info.milestone), colorSpecFromRole(ColorRole::Secondary, 0.16F),
      colorSpecFromRole(ColorRole::Secondary), scale
  ));
  page->addChild(std::move(hero));

  Flex* scope = addSection(*page, "What this page will manage", scale);
  scope->addChild(makeLabel(
      "This page is part of the staged implementation plan. The window, palette, search, sidebar, "
      "and renderer are already live; the controls and persistence for this category land in " +
          std::string(info.milestone) + ".",
      Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

  Flex* principles = addSection(*page, "Persistence rules", scale);
  principles->addChild(makeLabel(
      "Edits will be staged, validated against `umbriel config validate`, and written atomically to "
      "`umbriel-settings.toml`. Reset removes the managed override so the base configuration shows through.",
      Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));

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
      && (event.modifiers & KeyMod::Ctrl) != 0 && (event.sym == XKB_KEY_f || event.sym == XKB_KEY_F)) {
    if (m_searchInput != nullptr) {
      m_inputDispatcher.setFocus(m_searchInput->inputArea());
    }
    return;
  }
  m_inputDispatcher.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
}
