#include "app/window.h"

#include "app/shortcuts_inhibit.h"
#include "core/apply.h"
#include "core/external_edits.h"
#include "core/gsettings.h"
#include "core/log.h"
#include "core/mime_apps.h"
#include "core/xdg.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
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
  const std::string normalized = normalizedPageId(id);
  for (const Page page : allPages()) {
    if (normalizedPageId(pageInfo(page).title) == normalized) {
      return page;
    }
  }
  return Page::Overview;
}

bool SettingsWindow::isContentSearchPage(Page page) {
  switch (page) {
  case Page::Keybinds:
  case Page::Icons:
  case Page::Cursors:
  case Page::DefaultApps:
    return true;
  default:
    return false;
  }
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
      "M3 COMPLETE", colorSpecFromRole(ColorRole::Primary, 0.16F), colorSpecFromRole(ColorRole::Primary), scale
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

  const std::string placeholder = m_activePage == Page::Keybinds   ? "Search keybinds…"
      : m_activePage == Page::Icons                                 ? "Search icon themes…"
      : m_activePage == Page::Cursors                               ? "Search cursor themes…"
      : m_activePage == Page::DefaultApps                           ? "Search default apps…"
                                                                     : "Search settings…";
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

  if (isContentSearchPage(m_activePage)) {
    // Content-search pages filter their own rows while the search field is active.
    if (m_activePage == Page::Keybinds) {
      content->addChild(buildKeybindsPage(renderer, scale));
    } else if (m_activePage == Page::Icons) {
      content->addChild(buildIconsPage(renderer, scale));
    } else if (m_activePage == Page::Cursors) {
      content->addChild(buildCursorsPage(renderer, scale));
    } else if (m_activePage == Page::DefaultApps) {
      content->addChild(buildDefaultAppsPage(renderer, scale));
    } else {
      content->addChild(buildPlaceholderPage(renderer, scale));
    }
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
  addMilestoneRow(*milestones, "M3a", "Icons", "Done", scale);
  addMilestoneRow(*milestones, "M3b", "Cursors", "Done", scale);
  addMilestoneRow(*milestones, "M3c", "Default Apps", "Done", scale);
  addMilestoneRow(*milestones, "M4", "Appearance, Input, Layout, Advanced schema browser", "Next", scale);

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

void SettingsWindow::discardChanges() {
  m_store.discard();
  m_icons.discard();
  m_cursorDraft.discard();
  m_defaultApps.discard();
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
      m_applyNotice = fileEdits.error;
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
  if (m_store.dirty()) {
    const settings::ApplyResult result =
        settings::publishManagedSettings(m_state.configPath, m_state.managedPath, m_store.serialize());
    if (!result.ok) {
      m_applyNotice = result.error;
      m_applyNoticeError = true;
      kLog.warn("apply failed: {}", result.error);
      requestRebuild();
      return;
    }
    published = true;
    includeChanged = result.includeChanged;
    m_store.markSaved();
    m_state = umbriel::query(m_state.configPath);
    m_store.setPath(m_state.managedPath);
    if (!m_store.load(&m_storeError)) {
      m_applyNotice = m_storeError;
      m_applyNoticeError = true;
      requestRebuild();
      return;
    }
    m_keybindModKey = effectiveModKey().value_or("Super");
    reloadKeybinds();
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
  if (m_keybinds.inactiveCount > 0) {
    addStatusRow(*summary, "Inactive overrides", std::to_string(m_keybinds.inactiveCount), scale);
  }
  if (searching || m_keybindManagedOnly) {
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
      message = "No managed keybinds yet. Add a new managed binding above, then press Apply.";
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

  (void)renderer;
  return page;
}

std::unique_ptr<Node> SettingsWindow::buildIconsPage(Renderer& renderer, float scale) {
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
      .glyph = "apps",
      .glyphSize = 30.0F * scale,
      .color = colorSpecFromRole(ColorRole::Primary),
  }));
  heroRow->addChild(makeLabel(
      "Icons", Style::fontSizeHeader * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
  ));
  heroRow->addChild(makeBadge(
      "Live · M3", colorSpecFromRole(ColorRole::Primary, 0.16F), colorSpecFromRole(ColorRole::Primary), scale
  ));
  hero->addChild(std::move(heroRow));
  hero->addChild(makeLabel(
      "Icon themes are read from the XDG icon directories. Noctalia follows GSettings and GTK, while Qt and "
      "KDE configuration is kept in sync only when those environments are detected.",
      Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  page->addChild(std::move(hero));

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
      .glyph = "mouse",
      .glyphSize = 30.0F * scale,
      .color = colorSpecFromRole(ColorRole::Primary),
  }));
  heroRow->addChild(makeLabel(
      "Cursors", Style::fontSizeHeader * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
  ));
  heroRow->addChild(makeBadge(
      "Live · M3", colorSpecFromRole(ColorRole::Primary, 0.16F), colorSpecFromRole(ColorRole::Primary), scale
  ));
  hero->addChild(std::move(heroRow));
  hero->addChild(makeLabel(
      "Umbriel owns the live cursor through [input.cursor]. GTK settings and GSettings are synced so desktop "
      "applications follow the same theme and size.",
      Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  page->addChild(std::move(hero));

  const cursors::Effective effective = cursors::effective(m_store, m_state);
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

  Flex* status = addSection(*page, "Status", scale);
  addStatusRow(*status, "Selected theme", systemDefaultLabel(), scale);
  addStatusRow(
      *status, "Effective theme", effective.theme.empty() ? "System default" : effective.theme, scale
  );
  addStatusRow(*status, "Theme source", effective.themeSource, scale);
  addStatusRow(*status, "Selected size", std::to_string(m_cursorDraft.size) + " px", scale);
  addStatusRow(
      *status, "Effective size", std::to_string(effective.size) + " px  ·  " + effective.sizeSource, scale, true
  );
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
      .onClick = [this]() { reloadCursorThemes(); requestRebuild(); },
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
    const bool current = id == effective.theme;
    const bool staged = id == m_cursorDraft.theme && id != effective.theme;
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
  if (!effective.theme.empty() && !knownTheme(effective.theme)) {
    missingIds.push_back(effective.theme);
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
    const bool lhsCurrent = lhs->id == effective.theme;
    const bool rhsCurrent = rhs->id == effective.theme;
    if (lhsCurrent != rhsCurrent) {
      return lhsCurrent;
    }
    const bool lhsStaged = lhs->id == m_cursorDraft.theme && lhs->id != effective.theme;
    const bool rhsStaged = rhs->id == m_cursorDraft.theme && rhs->id != effective.theme;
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
        .text = "Rescan themes",
        .fontSize = Style::fontSizeCaption * scale,
        .variant = ButtonVariant::Outline,
        .minHeight = Style::controlHeightSm * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceSm * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = [this]() { reloadCursorThemes(); requestRebuild(); },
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
      ? effective.theme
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
      .glyph = "world",
      .glyphSize = 30.0F * scale,
      .color = colorSpecFromRole(ColorRole::Primary),
  }));
  heroRow->addChild(makeLabel(
      "Default Apps", Style::fontSizeHeader * scale, colorSpecFromRole(ColorRole::OnSurface), FontWeight::Bold
  ));
  heroRow->addChild(makeBadge(
      "Live · M3", colorSpecFromRole(ColorRole::Primary, 0.16F), colorSpecFromRole(ColorRole::Primary), scale
  ));
  hero->addChild(std::move(heroRow));
  hero->addChild(makeLabel(
      "Only $XDG_CONFIG_HOME/mimeapps.list is written. Lower-precedence mimeapps files and desktop-entry "
      "MIME declarations remain read-only inputs.",
      Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::OnSurfaceVariant)
  ));
  page->addChild(std::move(hero));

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
