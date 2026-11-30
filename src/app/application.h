#pragma once

#include "app/assets.h"
#include "core/umbriel.h"

#include "core/timer_manager.h"
#include "render/core/async_texture_cache.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "wayland/text_input_service.h"
#include "wayland/wayland_connection.h"

#include <filesystem>
#include <memory>
#include <string>

class SettingsWindow;

class Application {
public:
  Application();
  ~Application();

  Application(const Application&) = delete;
  Application& operator=(const Application&) = delete;

  bool initialize(float uiScale, const std::filesystem::path& configPath, std::string initialPage = "overview");
  int run();

private:
  bool connectWayland();
  void drainDeferred();
  [[nodiscard]] bool dispatchWaylandPending();

  WaylandConnection m_wayland;
  TextInputService m_textInput;
  GlSharedContext m_glShared;
  RenderContext m_renderContext;
  AsyncTextureCache m_asyncCache;
  std::unique_ptr<SettingsWindow> m_window;

  umbriel::State m_state;
  app::AssetPaths m_assets;
  float m_uiScale = 1.0F;
  bool m_running = false;
};
