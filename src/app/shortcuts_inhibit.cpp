#include "app/shortcuts_inhibit.h"

#include "core/log.h"
#include "wayland/wayland_connection.h"

#include "keyboard-shortcuts-inhibit-unstable-v1-client-protocol.h"

#include <algorithm>
#include <cstdint>
#include <string_view>
#include <wayland-client-core.h>

namespace {

  constexpr Logger kLog("shortcuts-inhibit");
  constexpr std::uint32_t kManagerVersion = 1;

  void inhibitorActive(void* /*data*/, zwp_keyboard_shortcuts_inhibitor_v1* /*inhibitor*/) {}
  void inhibitorInactive(void* /*data*/, zwp_keyboard_shortcuts_inhibitor_v1* /*inhibitor*/) {}

  const zwp_keyboard_shortcuts_inhibitor_v1_listener kInhibitorListener = {
      .active = inhibitorActive,
      .inactive = inhibitorInactive,
  };

} // namespace

ShortcutsInhibit::ShortcutsInhibit(WaylandConnection& connection) : m_connection(connection) {}

void ShortcutsInhibit::onGlobal(
    wl_registry* registry, std::uint32_t name, std::string_view interface, std::uint32_t version
) {
  if (m_manager != nullptr || interface != zwp_keyboard_shortcuts_inhibit_manager_v1_interface.name) {
    return;
  }
  const std::uint32_t bindVersion = std::min(version, kManagerVersion);
  m_manager = static_cast<zwp_keyboard_shortcuts_inhibit_manager_v1*>(
      wl_registry_bind(registry, name, &zwp_keyboard_shortcuts_inhibit_manager_v1_interface, bindVersion)
  );
  if (m_manager != nullptr) {
    kLog.info("keyboard shortcuts inhibitor available");
  }
}

void ShortcutsInhibit::releaseGlobals() {
  if (m_manager != nullptr) {
    zwp_keyboard_shortcuts_inhibit_manager_v1_destroy(m_manager);
    m_manager = nullptr;
  }
}

bool ShortcutsInhibit::available() const noexcept { return m_manager != nullptr; }

zwp_keyboard_shortcuts_inhibitor_v1* ShortcutsInhibit::inhibit(wl_surface* surface) const {
  if (m_manager == nullptr || surface == nullptr || m_connection.seat() == nullptr) {
    return nullptr;
  }
  zwp_keyboard_shortcuts_inhibitor_v1* inhibitor =
      zwp_keyboard_shortcuts_inhibit_manager_v1_inhibit_shortcuts(m_manager, surface, m_connection.seat());
  if (inhibitor != nullptr) {
    zwp_keyboard_shortcuts_inhibitor_v1_add_listener(inhibitor, &kInhibitorListener, nullptr);
  } else {
    kLog.warn("could not create a keyboard shortcuts inhibitor");
  }
  return inhibitor;
}

void ShortcutsInhibit::destroy(zwp_keyboard_shortcuts_inhibitor_v1* inhibitor) {
  if (inhibitor != nullptr) {
    zwp_keyboard_shortcuts_inhibitor_v1_destroy(inhibitor);
  }
}
