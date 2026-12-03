#pragma once

#include "app/assets.h"
#include "core/cursor_theme.h"
#include "core/cursors.h"
#include "core/default_apps.h"
#include "core/desktop_entry.h"
#include "core/icon_theme.h"
#include "core/icons.h"
#include "core/keybinds.h"
#include "core/schema.h"
#include "core/schema_values.h"
#include "core/settings_store.h"
#include "core/umbriel.h"
#include "core/window_rules.h"
#include "core/workspace_rules.h"
#include "core/workspaces.h"
#include "render/animation/animation_manager.h"
#include "render/scene/input_dispatcher.h"
#include "ui/controls/scroll_view.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

class AnimationManager;
class Box;
class Flex;
class Input;
class Node;
class RenderContext;
class Renderer;
class ShortcutsInhibit;
class ToplevelSurface;
class WaylandConnection;
struct KeyboardEvent;
struct PointerEvent;
struct wl_surface;
struct zwp_keyboard_shortcuts_inhibitor_v1;

class SettingsWindow {
public:
  SettingsWindow();
  ~SettingsWindow();

  SettingsWindow(const SettingsWindow&) = delete;
  SettingsWindow& operator=(const SettingsWindow&) = delete;

  bool initialize(
      WaylandConnection& wayland, RenderContext& renderContext, float uiScale, umbriel::State state,
      app::AssetPaths assets, ShortcutsInhibit* shortcuts, std::string initialPage = "overview"
  );

  void close();
  void setOnClose(std::function<void()> callback);

  [[nodiscard]] bool ownsKeyboardSurface(wl_surface* surface) const noexcept;
  [[nodiscard]] bool onPointerEvent(const PointerEvent& event);
  void onKeyboardEvent(const KeyboardEvent& event);

  [[nodiscard]] wl_surface* wlSurface() const noexcept;

private:
  enum class Page {
    Overview,
    General,
    Appearance,
    Displays,
    Input,
    Layout,
    WindowRules,
    HotCorners,
    Autostart,
    Keybinds,
    Icons,
    Cursors,
    DefaultApps,
    Advanced,
    Count,
  };

  struct PageInfo {
    std::string_view title;
    std::string_view glyph;
    std::string_view description;
    std::string_view milestone;
    std::string_view keywords;
    std::string_view id = {};
  };

  [[nodiscard]] static const PageInfo& pageInfo(Page page);
  [[nodiscard]] static const std::array<Page, 14>& allPages();
  [[nodiscard]] static Page pageFromId(std::string_view id);
  [[nodiscard]] static bool isContentSearchPage(Page page);

  void destroyWindow();
  void prepareFrame(bool needsUpdate, bool needsLayout);
  void buildScene(float width, float height);
  void resizeSceneChrome(float width, float height);
  void requestRebuild();
  void rebuildContent(Renderer& renderer);

  [[nodiscard]] std::unique_ptr<Node> buildHeader(Renderer& renderer, float scale);
  [[nodiscard]] std::unique_ptr<Node> buildFilterRow(float scale);
  [[nodiscard]] std::unique_ptr<Node> buildSidebar(float scale);
  [[nodiscard]] std::unique_ptr<Node> buildContent(Renderer& renderer, float scale);
  [[nodiscard]] std::unique_ptr<Node> buildOverview(Renderer& renderer, float scale);
  [[nodiscard]] std::unique_ptr<Node> buildGeneralPage(Renderer& renderer, float scale);
  [[nodiscard]] std::unique_ptr<Node> buildAppearancePage(Renderer& renderer, float scale);
  [[nodiscard]] std::unique_ptr<Node> buildInputPage(Renderer& renderer, float scale);
  [[nodiscard]] std::unique_ptr<Node> buildLayoutPage(Renderer& renderer, float scale);
  [[nodiscard]] std::unique_ptr<Node> buildWindowRulesPage(Renderer& renderer, float scale);
  [[nodiscard]] std::unique_ptr<Node> buildWindowRuleEditor(float scale);
  [[nodiscard]] std::unique_ptr<Node> buildWindowRulePicker(float scale);
  void addWindowRuleField(
      Flex& parent, const window_rules::RuleField& field, const window_rules::GeometryKeys& geometry,
      nlohmann::json& draft, float scale
  );
  void addWindowRulePositionField(
      Flex& parent, const window_rules::RuleField& field, nlohmann::json& draft, float scale
  );
  void refreshWindowRuleWindows();
  [[nodiscard]] std::unique_ptr<Node> buildHotCornersPage(Renderer& renderer, float scale);
  [[nodiscard]] std::unique_ptr<Node> buildAutostartPage(Renderer& renderer, float scale);
  [[nodiscard]] std::unique_ptr<Node> buildKeybindsPage(Renderer& renderer, float scale);
  [[nodiscard]] std::unique_ptr<Node> buildIconsPage(Renderer& renderer, float scale);
  [[nodiscard]] std::unique_ptr<Node> buildCursorsPage(Renderer& renderer, float scale);
  [[nodiscard]] std::unique_ptr<Node> buildDefaultAppsPage(Renderer& renderer, float scale);
  [[nodiscard]] std::unique_ptr<Node> buildDisplaysPage(Renderer& renderer, float scale);
  [[nodiscard]] std::unique_ptr<Node> buildDisplayArrangement(float scale);
  [[nodiscard]] std::unique_ptr<Node> buildAdvancedPage(Renderer& renderer, float scale);
  [[nodiscard]] std::unique_ptr<Node> buildSearchResults(float scale);
  [[nodiscard]] bool pageMatchesSearch(const PageInfo& info) const;
  void selectPage(Page page, bool clearSearch);
  [[nodiscard]] std::size_t selectedTabIndex(
      Page page, const std::vector<std::string>& ids
  ) const;
  void selectTab(Page page, std::string id);

  [[nodiscard]] umbriel::General generalValues() const;
  [[nodiscard]] bool effectiveGeneralBool(std::string_view path, bool fallback) const;
  [[nodiscard]] std::optional<std::string> effectiveModKey() const;
  void setGeneralBool(std::string_view path, bool value);
  void setModKey(std::string_view value);
  void resetGeneralPage();
  void resetIconsPage();
  void reloadIconThemes();
  void syncIconDraft();
  void resetCursorsPage();
  void reloadCursorThemes();
  void syncCursorDraft();
  void resetDefaultAppsPage();
  void reloadAppCatalog();
  void syncDefaultAppsDraft();
  void loadSchema();
  void refreshAppearance();
  void captureAppearanceBaseline();
  void resetAppearancePage();
  void refreshInput();
  void captureInputBaseline();
  void resetInputPage();
  void refreshLayout();
  void captureLayoutBaseline();
  void refreshOutputLayout();
  void captureOutputLayoutBaseline();
  void refreshWorkspaces();
  void refreshWorkspaceRules();
  void refreshWindowRules();
  void resetLayoutPage();
  void resetWindowRules();
  void refreshHotCorners();
  void captureHotCornersBaseline();
  void resetHotCornersPage();
  void refreshAutostart();
  void captureAutostartBaseline();
  void resetAutostartPage();
  void loadAdvancedSection(std::string_view section);
  void clearAdvancedCaches();
  void captureAdvancedBaseline();
  [[nodiscard]] bool hasPendingChanges() const;
  void applyChanges();
  void discardChanges();
  void reloadManagedStore();
  void reloadConfiguration();

  void addGeneralToggle(
      Flex& parent, std::string_view path, std::string_view title, std::string_view description,
      bool value, float scale
  );
  void addGeneralNotice(Flex& parent, float scale);

  void reloadKeybinds();
  void setKeybindRecording(bool recording);
  void addKeybind();
  void commitKeybindAction(std::string_view chord, std::string_view action);
  void commitKeybindChord(const keybinds::Binding& binding, std::string_view newChord);
  void deleteKeybind(std::string_view chord);
  void addKeybindNotice(Flex& parent, float scale);

  [[nodiscard]] std::string outputPath(std::string_view output, std::string_view key) const;
  [[nodiscard]] bool outputOverridden(std::string_view output, std::string_view key) const;
  [[nodiscard]] bool outputBool(std::string_view output, std::string_view key, bool fallback) const;
  [[nodiscard]] double outputDouble(std::string_view output, std::string_view key, double fallback) const;
  [[nodiscard]] std::optional<std::string> outputString(std::string_view output, std::string_view key) const;
  [[nodiscard]] std::optional<int> outputInt(std::string_view output, std::string_view key) const;
  [[nodiscard]] std::pair<int, int> outputPosition(const umbriel::Output& output) const;
  void setOutputBool(std::string_view output, std::string_view key, bool value);
  void setOutputDouble(std::string_view output, std::string_view key, double value);
  void setOutputString(std::string_view output, std::string_view key, std::string_view value);
  void setOutputInt(std::string_view output, std::string_view key, int value);
  void setOutputPosition(std::string_view output, int x, int y);
  void resetOutput(std::string_view output);
  void resetDisplaysPage();
  void refreshEnvironment();

  WaylandConnection* m_wayland = nullptr;
  RenderContext* m_renderContext = nullptr;
  umbriel::State m_state;
  app::AssetPaths m_assets;
  float m_uiScale = 1.0F;

  std::unique_ptr<ToplevelSurface> m_surface;
  std::unique_ptr<Node> m_sceneRoot;
  InputDispatcher m_inputDispatcher;
  AnimationManager m_animations;
  Box* m_background = nullptr;
  Flex* m_mainContainer = nullptr;
  Input* m_searchInput = nullptr;
  ScrollViewState m_sidebarScrollState;
  ScrollViewState m_contentScrollState;

  settings::Store m_store;
  std::string m_storeError;
  std::string m_applyNotice;
  bool m_applyNoticeError = false;

  ShortcutsInhibit* m_shortcuts = nullptr;
  zwp_keyboard_shortcuts_inhibitor_v1* m_shortcutInhibitor = nullptr;
  keybinds::State m_keybinds;
  std::string m_keybindNotice;
  bool m_keybindNoticeError = false;
  int m_keybindRecordingCount = 0;
  std::optional<KeyChord> m_newKeybindChord;
  std::string m_newKeybindAction;
  std::string m_editingKeybindChord;
  std::string m_editingKeybindAction;
  Input* m_keybindActionInput = nullptr;
  Input* m_keybindEditInput = nullptr;
  std::string m_keybindModKey;

  std::vector<icon_theme::Theme> m_iconThemes;
  icons::Draft m_icons;
  bool m_iconThemesLoaded = false;
  std::string m_iconsError;

  std::vector<cursor_theme::Theme> m_cursorThemes;
  cursors::Draft m_cursorDraft;
  bool m_cursorThemesLoaded = false;
  std::string m_cursorError;

  desktop_entry::Catalog m_appCatalog;
  bool m_appsLoaded = false;
  std::string m_appsError;
  default_apps::Draft m_defaultApps;
  std::string m_expandedCategory;

  schema::Catalog m_schema;
  schema_values::Snapshot m_appearanceSnapshot;
  std::unordered_map<std::string, nlohmann::json> m_appearanceBaseline;
  std::string m_schemaError;
  std::string m_appearanceError;
  schema_values::Snapshot m_inputSnapshot;
  std::unordered_map<std::string, nlohmann::json> m_inputBaseline;
  std::string m_inputError;
  schema_values::Snapshot m_layoutSnapshot;
  std::unordered_map<std::string, nlohmann::json> m_layoutBaseline;
  std::string m_layoutError;
  schema_values::Snapshot m_hotCornersSnapshot;
  std::unordered_map<std::string, nlohmann::json> m_hotCornersBaseline;
  std::string m_hotCornersError;
  schema_values::Snapshot m_autostartSnapshot;
  std::string m_autostartError;
  std::optional<nlohmann::json> m_autostartBaseline;
  schema_values::Snapshot m_outputSnapshot;
  std::unordered_map<std::string, nlohmann::json> m_outputBaseline;
  std::string m_outputError;
  workspaces::State m_workspaces;
  std::string m_workspacesError;
  workspace_rules::State m_workspaceRules;
  std::string m_workspaceRulesError;
  std::optional<nlohmann::json> m_workspaceRuleDraft;
  std::string m_workspaceRuleEditKey;
  std::string m_workspaceRuleError;
  window_rules::State m_windowRules;
  std::string m_windowRulesError;
  std::optional<nlohmann::json> m_windowRuleDraft;
  std::optional<std::size_t> m_windowRuleEditIndex;
  std::string m_windowRuleEditFingerprint;
  std::string m_windowRuleError;
  std::vector<window_rules::WindowInfo> m_windowRuleWindows;
  std::unordered_map<std::string, window_rules::UsableArea> m_windowRuleUsableAreas;
  std::string m_windowRuleWindowsError;
  window_rules::CaptureOptions m_windowRuleCapture;
  std::string m_windowRuleCaptureNotice;
  bool m_windowRulePickerOpen = false;
  bool m_windowRuleShowHidden = false;
  bool m_advancedShowAll = false;
  bool m_advancedModifiedOnly = false;
  std::set<std::string> m_advancedExpanded;
  std::unordered_map<std::string, schema_values::Snapshot> m_advancedSnapshots;
  std::unordered_map<std::string, std::string> m_advancedErrors;
  std::unordered_map<std::string, nlohmann::json> m_advancedBaseline;

  Page m_activePage = Page::Overview;
  std::unordered_map<Page, std::string> m_pageTabs;
  std::unordered_map<Page, std::unordered_set<std::string>> m_pageExpandedSections;
  std::string m_searchQuery;
  std::size_t m_searchCaret = 0;
  bool m_restoreSearchCaret = false;
  bool m_showAdvanced = false;
  bool m_keybindManagedOnly = false;
  std::string m_selectedOutput;
  bool m_pointerInside = false;
  bool m_rebuildRequested = false;
  bool m_focusSearchOnRebuild = false;
  float m_lastWidth = 0.0F;
  float m_lastHeight = 0.0F;
  std::function<void()> m_onClose;
};
