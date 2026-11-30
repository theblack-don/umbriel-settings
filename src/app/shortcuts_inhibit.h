#pragma once

#include "wayland/wayland_extension.h"

struct wl_surface;
struct zwp_keyboard_shortcuts_inhibit_manager_v1;
struct zwp_keyboard_shortcuts_inhibitor_v1;

class WaylandConnection;

// Binds zwp_keyboard_shortcuts_inhibit_manager_v1 so a chord recorder can
// capture shortcuts that the compositor would otherwise consume.
class ShortcutsInhibit final : public WaylandExtension {
public:
  explicit ShortcutsInhibit(WaylandConnection& connection);

  void onGlobal(wl_registry* registry, std::uint32_t name, std::string_view interface, std::uint32_t version) override;
  void releaseGlobals() override;

  [[nodiscard]] bool available() const noexcept;
  [[nodiscard]] zwp_keyboard_shortcuts_inhibitor_v1* inhibit(wl_surface* surface) const;
  static void destroy(zwp_keyboard_shortcuts_inhibitor_v1* inhibitor);

private:
  WaylandConnection& m_connection;
  zwp_keyboard_shortcuts_inhibit_manager_v1* m_manager = nullptr;
};
