#include "app/application.h"

#include "app/palette.h"
#include "app/shortcuts_inhibit.h"
#include "app/window.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "wayland/surface.h"
#include "wayland/toplevel_surface.h"
#include "wayland/wayland_seat.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <limits>
#include <poll.h>
#include <stdexcept>
#include <utility>
#include <wayland-client-core.h>

namespace {
  constexpr Logger kLog("app");
}

Application::Application() = default;

Application::~Application() {
  // TextInputService is declared after WaylandConnection, so it would otherwise
  // be destroyed while the connection still holds a pointer to it.
  m_wayland.setTextInputService(nullptr);
  m_window.reset();
}

bool Application::connectWayland() {
  m_wayland.setTextInputService(&m_textInput);
  if (!m_wayland.connect()) {
    kLog.error("failed to connect to the Wayland display");
    return false;
  }
  return true;
}

bool Application::initialize(
    float uiScale, const std::filesystem::path& configPath, std::string initialPage
) {
  m_uiScale = std::max(0.5F, uiScale);
  m_assets = app::locateAssets();
  m_state = umbriel::query(configPath);

  m_wayland.setPointerEventCallback([this](const PointerEvent& event) {
    if (m_window != nullptr) {
      (void)m_window->onPointerEvent(event);
    }
  });
  m_wayland.setKeyboardEventCallback([this](const KeyboardEvent& event) {
    if (m_window != nullptr && m_window->ownsKeyboardSurface(m_wayland.lastKeyboardSurface())) {
      m_window->onKeyboardEvent(event);
    }
  });

  if (!connectWayland()) {
    return false;
  }

  try {
    m_glShared.initialize(m_wayland.display(), true);
  } catch (const std::exception& error) {
    kLog.error("failed to initialize the EGL share context: {}", error.what());
    return false;
  }

  m_asyncCache.initialize(&m_glShared);
  m_renderContext.initialize(m_glShared);
  m_renderContext.setAsyncTextureCache(&m_asyncCache);
  m_renderContext.setTextFontFamily("sans-serif");

  app::installPalette(m_state);

  ShortcutsInhibit& shortcuts = m_wayland.extension<ShortcutsInhibit>();
  m_window = std::make_unique<SettingsWindow>();
  m_window->setOnClose([this]() { m_running = false; });
  if (!m_window->initialize(
          m_wayland, m_renderContext, m_uiScale, m_state, m_assets, &shortcuts, std::move(initialPage)
      )) {
    m_window.reset();
    return false;
  }

  m_running = true;
  return true;
}

bool Application::dispatchWaylandPending() {
  if (wl_display_dispatch_pending(m_wayland.display()) < 0) {
    kLog.error("Wayland dispatch failed: {}", m_wayland.describeDisplayError(errno));
    return false;
  }
  return true;
}

void Application::drainDeferred() {
  auto pending = DeferredCall::takePending();
  for (auto& callback : pending) {
    if (callback) {
      callback();
    }
  }
}

int Application::run() {
  if (!m_running || m_window == nullptr) {
    return 1;
  }

  while (m_running) {
    drainDeferred();

    while (wl_display_prepare_read(m_wayland.display()) != 0) {
      if (wl_display_dispatch_pending(m_wayland.display()) < 0) {
        kLog.error("Wayland dispatch failed: {}", m_wayland.describeDisplayError(errno));
        m_running = false;
        break;
      }
    }
    if (!m_running) {
      break;
    }

    int flushResult = 0;
    do {
      flushResult = wl_display_flush(m_wayland.display());
    } while (flushResult < 0 && errno == EINTR);

    bool flushBlocked = false;
    if (flushResult < 0) {
      if (errno != EAGAIN) {
        wl_display_cancel_read(m_wayland.display());
        kLog.error("Wayland flush failed: {}", m_wayland.describeDisplayError(errno));
        break;
      }
      flushBlocked = true;
    }

    std::vector<pollfd> fds;
    fds.push_back({
        .fd = wl_display_get_fd(m_wayland.display()),
        .events = static_cast<short>(POLLIN | (flushBlocked ? POLLOUT : 0)),
        .revents = 0,
    });

    const std::size_t asyncStart = m_asyncCache.addPollFds(fds);
    const std::size_t asyncCount = fds.size() - asyncStart;

    const int deferredFd = DeferredCall::wakeFd();
    if (deferredFd >= 0) {
      fds.push_back({.fd = deferredFd, .events = POLLIN, .revents = 0});
    }

    int timeout = TimerManager::instance().pollTimeoutMs();
    const int repeatTimeout = m_wayland.repeatPollTimeoutMs();
    if (repeatTimeout >= 0) {
      timeout = timeout < 0 ? repeatTimeout : std::min(timeout, repeatTimeout);
    }
    if (Surface::hasPendingFrameWork() || Surface::hasPendingRenders()) {
      timeout = 0;
    }

    const int pollResult = ::poll(fds.data(), fds.size(), timeout);
    if (pollResult < 0) {
      wl_display_cancel_read(m_wayland.display());
      if (errno == EINTR) {
        continue;
      }
      kLog.error("poll failed: {}", errno);
      break;
    }

    const short waylandEvents = fds.front().revents;
    if ((waylandEvents & (POLLIN | POLLERR | POLLHUP)) != 0) {
      if (wl_display_read_events(m_wayland.display()) < 0) {
        kLog.error("Wayland read failed: {}", m_wayland.describeDisplayError(errno));
        break;
      }
    } else {
      wl_display_cancel_read(m_wayland.display());
    }

    if (!dispatchWaylandPending()) {
      break;
    }

    if ((waylandEvents & (POLLERR | POLLHUP)) != 0) {
      kLog.warn("Wayland connection hung up");
      break;
    }

    if (flushBlocked && (waylandEvents & POLLOUT) != 0) {
      int retry = 0;
      do {
        retry = wl_display_flush(m_wayland.display());
      } while (retry < 0 && errno == EINTR);
      (void)retry;
    }

    if (deferredFd >= 0 && (fds.back().revents & (POLLIN | POLLERR | POLLHUP)) != 0) {
      DeferredCall::drainWakeFd();
    }

    if (asyncCount > 0) {
      m_asyncCache.dispatch(fds, asyncStart);
    }

    TimerManager::instance().tick();
    m_wayland.repeatTick();
    Surface::drainPendingFrameWork();
    Surface::drainPendingRenders();
  }

  m_window.reset();
  m_wayland.setTextInputService(nullptr);
  return 0;
}
