#include "core/schema_meta.h"

#include <cctype>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

  using schema_meta::FieldMeta;

  const std::unordered_map<std::string, FieldMeta>& appearanceMeta() {
    static const std::unordered_map<std::string, FieldMeta> kMeta{
        {"appearance.border_width",
         {.label = "Border width", .unit = "px", .description = "Thickness of the focused window border."}},
        {"appearance.outer_border_width",
         {.label = "Outer border width", .unit = "px", .description = "Additional border around the whole window."}},
        {"appearance.corner_radius",
         {.label = "Corner radius", .unit = "px", .description = "Window corner rounding."}},
        {"appearance.drag_opacity",
         {.label = "Drag opacity", .unit = "", .description = "Opacity while a window is being dragged."}},
        {"appearance.opaque_fullscreen",
         {.label = "Opaque fullscreen", .unit = "", .description = "Disable transparency for fullscreen windows."}},
        {"appearance.prefer_no_csd",
         {.label = "Prefer no CSD", .unit = "", .description = "Ask clients to avoid client-side decorations."}},

        {"appearance.blur.enabled",
         {.label = "Blur", .unit = "", .description = "Enable background blur."}},
        {"appearance.blur.optimized",
         {.label = "Optimized blur", .unit = "", .description = "Use the optimized blur path."}},
        {"appearance.blur.passes",
         {.label = "Blur passes", .unit = "", .description = "Number of blur passes."}},
        {"appearance.blur.radius",
         {.label = "Blur radius", .unit = "px", .description = "Blur kernel radius."}},
        {"appearance.blur.noise",
         {.label = "Blur noise", .unit = "", .description = "Noise added to blurred regions."}},
        {"appearance.blur.brightness",
         {.label = "Blur brightness", .unit = "", .description = "Brightness adjustment for blurred regions."}},
        {"appearance.blur.contrast",
         {.label = "Blur contrast", .unit = "", .description = "Contrast adjustment for blurred regions."}},
        {"appearance.blur.saturation",
         {.label = "Blur saturation", .unit = "", .description = "Saturation adjustment for blurred regions."}},

        {"appearance.shadow.enabled",
         {.label = "Shadow", .unit = "", .description = "Enable window shadows."}},
        {"appearance.shadow.softness",
         {.label = "Shadow softness", .unit = "px", .description = "Softness of the window shadow."}},
        {"appearance.shadow.offset_x",
         {.label = "Shadow X offset", .unit = "px", .description = "Horizontal shadow offset."}},
        {"appearance.shadow.offset_y",
         {.label = "Shadow Y offset", .unit = "px", .description = "Vertical shadow offset."}},

        {"appearance.title_bar.mode",
         {.label = "Title bar mode", .unit = "", .description = "When the compositor draws a title bar."}},
        {"appearance.title_bar.height",
         {.label = "Title bar height", .unit = "px", .description = "Height of compositor title bars."}},
        {"appearance.title_bar.font",
         {.label = "Title bar font", .unit = "", .description = "Font used by compositor title bars."}},
        {"appearance.title_bar.title_align",
         {.label = "Title alignment", .unit = "", .description = "Alignment of the title text."}},
        {"appearance.title_bar.button_position",
         {.label = "Button position", .unit = "", .description = "Side of the title bar used by buttons."}},
        {"appearance.title_bar.buttons",
         {.label = "Title bar buttons", .unit = "", .description = "Ordered title bar buttons."}},
        {"appearance.title_bar.button_size",
         {.label = "Button size", .unit = "px", .description = "Size of title bar buttons."}},
        {"appearance.title_bar.button_gap",
         {.label = "Button gap", .unit = "px", .description = "Space between title bar buttons."}},
        {"appearance.title_bar.button_padding",
         {.label = "Button padding", .unit = "px", .description = "Padding inside title bar buttons."}},
        {"appearance.title_bar.button_corner_radius",
         {.label = "Button corner radius", .unit = "px", .description = "Corner rounding for title bar buttons."}},
        {"appearance.title_bar.button_glyph",
         {.label = "Button glyph", .unit = "", .description = "When title bar button glyphs are shown."}},
        {"appearance.title_bar.button_glyph_size",
         {.label = "Button glyph size", .unit = "px", .description = "Size of title bar button glyphs."}},
        {"appearance.title_bar.button_glyph_stroke",
         {.label = "Button glyph stroke", .unit = "px", .description = "Stroke width of title bar button glyphs."}},
        {"appearance.title_bar.button_background",
         {.label = "Button background", .unit = "", .description = "Draw backgrounds behind title bar buttons."}},

        {"appearance.tab_bar.visible",
         {.label = "Show tab bar", .unit = "", .description = "Show the tab bar."}},
        {"appearance.tab_bar.hide_when_single",
         {.label = "Hide with one tab", .unit = "",
          .description = "Hide the tab bar when only one tab is open."}},
        {"appearance.tab_bar.style",
         {.label = "Tab style", .unit = "", .description = "Visual style of tabs."}},
        {"appearance.tab_bar.position",
         {.label = "Tab bar position", .unit = "", .description = "Where the tab bar is placed."}},
        {"appearance.tab_bar.height",
         {.label = "Tab bar height", .unit = "px", .description = "Height of the tab bar."}},
        {"appearance.tab_bar.font",
         {.label = "Tab bar font", .unit = "", .description = "Font used by the tab bar."}},
        {"appearance.tab_bar.title_format",
         {.label = "Tab title format", .unit = "", .description = "Format string used for tab titles."}},
        {"appearance.tab_bar.title_align",
         {.label = "Tab title alignment", .unit = "", .description = "Alignment of tab titles."}},
        {"appearance.tab_bar.padding",
         {.label = "Tab bar padding", .unit = "px", .description = "Padding around the tab bar."}},
        {"appearance.tab_bar.tab_gap",
         {.label = "Tab gap", .unit = "px", .description = "Space between tabs."}},
        {"appearance.tab_bar.gap",
         {.label = "Tab bar gap", .unit = "px", .description = "Space between the tab bar and content."}},
        {"appearance.tab_bar.corner_radius",
         {.label = "Tab corner radius", .unit = "px", .description = "Corner rounding for tabs."}},
        {"appearance.tab_bar.max_tabs",
         {.label = "Maximum tabs", .unit = "", .description = "Maximum tabs before overflow handling."}},
        {"appearance.tab_bar.overflow",
         {.label = "Tab overflow", .unit = "", .description = "How overflowing tabs behave."}},
    };
    return kMeta;
  }

  const std::unordered_map<std::string, FieldMeta>& inputMeta() {
    static const std::unordered_map<std::string, FieldMeta> kMeta{
        {"input.keyboard.layout",
         {.label = "Layout", .unit = "", .description = "XKB layout used by the compositor."}},
        {"input.keyboard.variant",
         {.label = "Variant", .unit = "", .description = "XKB variant for the selected layout."}},
        {"input.keyboard.model",
         {.label = "Model", .unit = "", .description = "XKB keyboard model."}},
        {"input.keyboard.options",
         {.label = "Options", .unit = "", .description = "Comma-separated XKB options."}},
        {"input.keyboard.repeat_rate",
         {.label = "Repeat rate", .unit = "Hz", .description = "Key repeat rate in keys per second."}},
        {"input.keyboard.repeat_delay",
         {.label = "Repeat delay", .unit = "ms", .description = "Delay before key repeat starts."}},
        {"input.keyboard.numlock_toggle",
         {.label = "Num Lock toggle", .unit = "", .description = "Toggle Num Lock when the keyboard is connected."}},
        {"input.keyboard.track_layout",
         {.label = "Track layout", .unit = "", .description = "Scope used for per-window keyboard layouts."}},

        {"input.focus.follows_mouse",
         {.label = "Focus follows mouse", .unit = "", .description = "How pointer movement changes focus."}},
        {"input.focus.follows_mouse_max_scroll",
         {.label = "Maximum scroll distance", .unit = "px",
          .description = "Pointer distance allowed before focus follows the mouse."}},
        {"input.focus.hover_raises",
         {.label = "Hover raises", .unit = "", .description = "Raise windows when the pointer hovers over them."}},
        {"input.client_window_drag",
         {.label = "Client window drag", .unit = "", .description = "Allow clients to request interactive window dragging."}},
        {"input.middle_click_paste",
         {.label = "Middle click paste", .unit = "", .description = "Paste the primary selection with a middle click."}},
        {"input.mod_right_double_click",
         {.label = "Mod right double click", .unit = "",
          .description = "Action for a double click of Mod plus the right mouse button."}},
        {"input.window_drag_toggle",
         {.label = "Window drag toggle", .unit = "",
          .description = "Toggle floating or pinned state when dragging with Mod."}},

        {"input.mouse.sensitivity",
         {.label = "Sensitivity", .unit = "", .description = "Pointer sensitivity factor."}},
        {"input.mouse.accel_profile",
         {.label = "Acceleration profile", .unit = "",
          .description = "Pointer acceleration profile; custom curves are allowed."}},
        {"input.mouse.natural_scroll",
         {.label = "Natural scroll", .unit = "", .description = "Invert vertical scrolling."}},
        {"input.mouse.left_handed",
         {.label = "Left handed", .unit = "", .description = "Swap the primary and secondary mouse buttons."}},
        {"input.mouse.scroll_button",
         {.label = "Scroll button", .unit = "", .description = "Button used for scrolling when held."}},
        {"input.mouse.scroll_button_lock",
         {.label = "Scroll button lock", .unit = "",
          .description = "Keep scroll-button mode active until pressed again."}},
        {"input.mouse.scroll_wheel_step",
         {.label = "Wheel step", .unit = "px", .description = "Distance moved per wheel step."}},

        {"input.touchpad.enabled",
         {.label = "Touchpad", .unit = "", .description = "Enable the touchpad."}},
        {"input.touchpad.tap",
         {.label = "Tap to click", .unit = "", .description = "Tap to click."}},
        {"input.touchpad.tap_and_drag",
         {.label = "Tap and drag", .unit = "", .description = "Tap and drag to select."}},
        {"input.touchpad.drag_lock",
         {.label = "Drag lock", .unit = "", .description = "Keep dragging after a tap-and-drag gesture."}},
        {"input.touchpad.natural_scroll",
         {.label = "Natural scroll", .unit = "", .description = "Invert vertical touchpad scrolling."}},
        {"input.touchpad.left_handed",
         {.label = "Left handed", .unit = "", .description = "Swap touchpad button mapping."}},
        {"input.touchpad.disable_while_typing",
         {.label = "Disable while typing", .unit = "", .description = "Disable the touchpad while typing."}},
        {"input.touchpad.disable_on_external_mouse",
         {.label = "Disable with mouse", .unit = "",
          .description = "Disable the touchpad when a mouse is connected."}},
        {"input.touchpad.accel_profile",
         {.label = "Acceleration profile", .unit = "",
          .description = "Touchpad acceleration profile; custom curves are allowed."}},
        {"input.touchpad.sensitivity",
         {.label = "Sensitivity", .unit = "", .description = "Touchpad sensitivity factor."}},
        {"input.touchpad.scroll_factor",
         {.label = "Scroll factor", .unit = "", .description = "Touchpad scroll speed, uniform or per axis."}},
        {"input.touchpad.scroll_method",
         {.label = "Scroll method", .unit = "", .description = "Touchpad scrolling method."}},
        {"input.touchpad.click_method",
         {.label = "Click method", .unit = "", .description = "Touchpad click method."}},
        {"input.touchpad.tap_button_map",
         {.label = "Tap button map", .unit = "", .description = "Button order produced by two-finger taps."}},

        {"input.tablet.calibration_matrix",
         {.label = "Calibration matrix", .unit = "", .description = "Calibration matrix for the tablet."}},
        {"input.tablet.enabled",
         {.label = "Tablet", .unit = "", .description = "Enable the tablet."}},
        {"input.tablet.left_handed",
         {.label = "Left handed", .unit = "", .description = "Swap tablet stylus buttons."}},
        {"input.tablet.map_to_focused_output",
         {.label = "Map to focused output", .unit = "",
          .description = "Map the tablet to the focused output."}},
        {"input.tablet.map_to_focused_window",
         {.label = "Map to focused window", .unit = "",
          .description = "Map the tablet to the focused window."}},
        {"input.tablet.map_to_output",
         {.label = "Map to output", .unit = "", .description = "Output the tablet is mapped to."}},

        {"input.touch.enabled",
         {.label = "Touch", .unit = "", .description = "Enable touch input."}},
        {"input.touch.map_to_output",
         {.label = "Map to output", .unit = "", .description = "Output touch input is mapped to."}},

        {"input.cursor.hardware_cursor",
         {.label = "Hardware cursor", .unit = "", .description = "Use the hardware cursor plane when available."}},
        {"input.cursor.follows_focus",
         {.label = "Follows focus", .unit = "", .description = "Move the cursor when focus changes."}},
        {"input.cursor.hide_when_typing",
         {.label = "Hide while typing", .unit = "", .description = "Hide the cursor while typing."}},
        {"input.cursor.hide_on_touch",
         {.label = "Hide on touch", .unit = "", .description = "Hide the cursor on touch input."}},
        {"input.cursor.hide_timeout_ms",
         {.label = "Hide timeout", .unit = "ms", .description = "Delay before the cursor is hidden."}},

        {"input.drag_edge_scroll.enabled",
         {.label = "Drag edge scroll", .unit = "", .description = "Scroll by dragging at the workspace edge."}},
        {"input.drag_edge_scroll.trigger_zone",
         {.label = "Trigger zone", .unit = "px", .description = "Edge zone width that starts drag scrolling."}},
        {"input.drag_edge_scroll.delay_ms",
         {.label = "Delay", .unit = "ms", .description = "Delay before drag scrolling starts."}},
        {"input.drag_edge_scroll.max_speed",
         {.label = "Maximum speed", .unit = "px/s", .description = "Maximum drag-scroll speed."}},
    };
    return kMeta;
  }

  const std::unordered_map<std::string, FieldMeta>& layoutMeta() {
    static const std::unordered_map<std::string, FieldMeta> kMeta{
        {"layout.mode",
         {.label = "Layout mode", .unit = "",
          .description = "Global layout used by outputs without an override."}},
        {"layout.gap",
         {.label = "Gap", .unit = "px", .description = "Gap between tiled windows."}},
        {"layout.client_maximize",
         {.label = "Client maximize", .unit = "",
          .description = "How clients that request maximization are tiled."}},
        {"layout.extent_presets",
         {.label = "Extent presets", .unit = "",
          .description = "Extent fractions offered when resizing tiled windows."}},
        {"layout.new_exits_fullscreen",
         {.label = "New windows exit fullscreen", .unit = "",
          .description = "Where newly opened windows exit fullscreen."}},

        {"layout.scrolling.center_underfull_strip",
         {.label = "Center underfull strip", .unit = "", .description = "Center a strip that is not full."}},
        {"layout.scrolling.center_focused",
         {.label = "Center focused", .unit = "", .description = "When to center the focused window."}},
        {"layout.scrolling.center_on_overview_select",
         {.label = "Center on overview select", .unit = "",
          .description = "Center the selected workspace in the overview."}},
        {"layout.scrolling.default_extent_fraction",
         {.label = "Default extent fraction", .unit = "",
          .description = "Default extent for scrolling windows."}},

        {"layout.dwindle.preserve_split",
         {.label = "Preserve split", .unit = "",
          .description = "Keep the existing split when a window closes."}},
        {"layout.dwindle.new_toward_cursor",
         {.label = "New toward cursor", .unit = "", .description = "Open new windows toward the cursor."}},

        {"layout.master.position",
         {.label = "Master position", .unit = "",
          .description = "Side of the screen used by the master column."}},
        {"layout.master.default_width_fraction",
         {.label = "Default width fraction", .unit = "", .description = "Width of the master column."}},
        {"layout.master.new_on_top",
         {.label = "New on top", .unit = "", .description = "Place new windows at the top of the stack."}},
        {"layout.master.new_becomes_master",
         {.label = "New becomes master", .unit = "", .description = "Make new windows the master."}},

        {"layout.stacking.drop_zones",
         {.label = "Drop zones", .unit = "", .description = "Show drop zones while dragging windows."}},

        {"layout.tabs.default_display",
         {.label = "Default display", .unit = "", .description = "Display mode for new tab groups."}},
        {"layout.tabs.new_tab_position",
         {.label = "New tab position", .unit = "", .description = "Where new tabs are inserted."}},
        {"layout.tabs.wrap_focus",
         {.label = "Wrap focus", .unit = "", .description = "Wrap focus across tab edges."}},
        {"layout.tabs.scroll_switches_tabs",
         {.label = "Scroll switches tabs", .unit = "",
          .description = "Scroll on the tab bar to switch tabs."}},
        {"layout.tabs.middle_click_closes",
         {.label = "Middle click closes", .unit = "", .description = "Close tabs with a middle click."}},

        {"layout.struts.left",
         {.label = "Left strut", .unit = "px", .description = "Reserved space on the left edge."}},
        {"layout.struts.right",
         {.label = "Right strut", .unit = "px", .description = "Reserved space on the right edge."}},
        {"layout.struts.top",
         {.label = "Top strut", .unit = "px", .description = "Reserved space on the top edge."}},
        {"layout.struts.bottom",
         {.label = "Bottom strut", .unit = "px", .description = "Reserved space on the bottom edge."}},

        {"workspaces.back_and_forth",
         {.label = "Back and forth", .unit = "",
          .description = "Toggle between the current and previous workspace."}},
        {"workspaces.empty_above",
         {.label = "Empty above", .unit = "",
          .description = "Keep an empty workspace above occupied ones."}},

        {"overview.background_blur",
         {.label = "Background blur", .unit = "", .description = "Blur the background behind the overview."}},
        {"overview.zoom",
         {.label = "Zoom", .unit = "", .description = "Overview zoom level."}},
        {"overview.scroll_factor_horizontal",
         {.label = "Horizontal scroll factor", .unit = "", .description = "Horizontal overview scroll speed."}},
        {"overview.scroll_factor_vertical",
         {.label = "Vertical scroll factor", .unit = "", .description = "Vertical overview scroll speed."}},
        {"overview.shortcuts",
         {.label = "Shortcuts", .unit = "", .description = "Show overview shortcut hints."}},
        {"overview.shortcut_keys",
         {.label = "Shortcut keys", .unit = "", .description = "Keys shown for overview shortcuts."}},
        {"overview.workspace_wallpaper",
         {.label = "Workspace wallpaper", .unit = "",
          .description = "Show the workspace wallpaper in the overview."}},

        {"workspace[].layout.mode",
         {.label = "Layout mode", .unit = "", .description = "Layout applied to this workspace rule."}},
        {"workspace[].layout.gap",
         {.label = "Gap", .unit = "px", .description = "Gap between tiled windows for this rule."}},
        {"workspace[].layout.struts.left",
         {.label = "Left strut", .unit = "px", .description = "Reserved space on the left edge."}},
        {"workspace[].layout.struts.right",
         {.label = "Right strut", .unit = "px", .description = "Reserved space on the right edge."}},
        {"workspace[].layout.struts.top",
         {.label = "Top strut", .unit = "px", .description = "Reserved space on the top edge."}},
        {"workspace[].layout.struts.bottom",
         {.label = "Bottom strut", .unit = "px", .description = "Reserved space on the bottom edge."}},
        {"workspace[].layout.scrolling.default_extent_fraction",
         {.label = "Initial column fraction", .unit = "",
          .description = "Initial scrolling column fraction for this rule."}},
        {"workspace[].layout.master.position",
         {.label = "Master position", .unit = "",
          .description = "Side of the screen used by the master column."}},
        {"workspace[].layout.master.default_width_fraction",
         {.label = "Master width fraction", .unit = "",
          .description = "Width of the master column for this rule."}},
        {"workspace[].layout.dwindle.preserve_split",
         {.label = "Preserve split", .unit = "",
          .description = "Keep the existing split when a window closes."}},
        {"workspace[].layout.new_exits_fullscreen",
         {.label = "New fullscreen exits", .unit = "",
          .description = "Where newly opened windows exit fullscreen for this rule."}},

        {"output.<name>.layout.mode",
         {.label = "Layout mode", .unit = "",
          .description = "Per-output layout override; inherits the global mode when unset."}},
        {"output.<name>.layout.scrolling.default_extent_fraction",
         {.label = "Default extent fraction", .unit = "",
          .description = "Per-output scrolling extent; inherits the global value when unset."}},
        {"output.<name>.workspace_axis",
         {.label = "Workspace axis", .unit = "",
          .description = "Axis used to arrange workspaces on this output."}},
        {"output.<name>.cyclic_workspaces",
         {.label = "Cyclic workspaces", .unit = "",
          .description = "Wrap workspace navigation on this output."}},
    };
    return kMeta;
  }

  const std::unordered_map<std::string, FieldMeta>& hotCornerMeta() {
    static const std::unordered_map<std::string, FieldMeta> kMeta{
        {"hot_corners.top_left.enabled",
         {.label = "Enabled", .unit = "", .description = "Enable the top-left hot corner."}},
        {"hot_corners.top_left.delay_ms",
         {.label = "Delay", .unit = "ms", .description = "Delay before the top-left action runs."}},
        {"hot_corners.top_left.action",
         {.label = "Action", .unit = "",
          .description = "Umbriel action or spawn command for the top-left corner."}},
        {"hot_corners.top_right.enabled",
         {.label = "Enabled", .unit = "", .description = "Enable the top-right hot corner."}},
        {"hot_corners.top_right.delay_ms",
         {.label = "Delay", .unit = "ms", .description = "Delay before the top-right action runs."}},
        {"hot_corners.top_right.action",
         {.label = "Action", .unit = "",
          .description = "Umbriel action or spawn command for the top-right corner."}},
        {"hot_corners.bottom_left.enabled",
         {.label = "Enabled", .unit = "", .description = "Enable the bottom-left hot corner."}},
        {"hot_corners.bottom_left.delay_ms",
         {.label = "Delay", .unit = "ms", .description = "Delay before the bottom-left action runs."}},
        {"hot_corners.bottom_left.action",
         {.label = "Action", .unit = "",
          .description = "Umbriel action or spawn command for the bottom-left corner."}},
        {"hot_corners.bottom_right.enabled",
         {.label = "Enabled", .unit = "", .description = "Enable the bottom-right hot corner."}},
        {"hot_corners.bottom_right.delay_ms",
         {.label = "Delay", .unit = "ms", .description = "Delay before the bottom-right action runs."}},
        {"hot_corners.bottom_right.action",
         {.label = "Action", .unit = "",
          .description = "Umbriel action or spawn command for the bottom-right corner."}},
    };
    return kMeta;
  }

  bool containsInsensitive(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) {
      return true;
    }
    const auto lower = [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); };
    for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
      bool match = true;
      for (std::size_t j = 0; j < needle.size(); ++j) {
        if (lower(haystack[i + j]) != lower(needle[j])) {
          match = false;
          break;
        }
      }
      if (match) {
        return true;
      }
    }
    return false;
  }

  std::string titleCase(std::string_view text) {
    std::string result(text);
    bool capitalize = true;
    for (char& c : result) {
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
    return result;
  }

  std::string autoUnit(std::string_view path) {
    const std::size_t dot = path.rfind('.');
    const std::string_view leaf = dot == std::string_view::npos ? path : path.substr(dot + 1);
    if (leaf.ends_with("_ms")) {
      return "ms";
    }
    for (const std::string_view token :
         {"width", "height", "radius", "gap", "padding", "offset", "softness", "size", "stroke"}) {
      if (leaf.find(token) != std::string_view::npos) {
        return "px";
      }
    }
    return {};
  }

} // namespace

namespace schema_meta {

  const std::vector<Section>& appearanceSections() {
    static const std::vector<Section> kSections{
        Section{
            .id = "window-frame",
            .title = "Window frame",
            .paths = {
                "appearance.border_width",
                "appearance.outer_border_width",
                "appearance.corner_radius",
                "appearance.drag_opacity",
                "appearance.opaque_fullscreen",
                "appearance.prefer_no_csd",
            },
        },
        Section{
            .id = "blur",
            .title = "Blur",
            .paths = {
                "appearance.blur.enabled",
                "appearance.blur.optimized",
                "appearance.blur.passes",
                "appearance.blur.radius",
                "appearance.blur.noise",
                "appearance.blur.brightness",
                "appearance.blur.contrast",
                "appearance.blur.saturation",
            },
        },
        Section{
            .id = "shadow",
            .title = "Shadow",
            .paths = {
                "appearance.shadow.enabled",
                "appearance.shadow.softness",
                "appearance.shadow.offset_x",
                "appearance.shadow.offset_y",
            },
        },
        Section{
            .id = "title-bar",
            .title = "Title bar",
            .paths = {
                "appearance.title_bar.mode",
                "appearance.title_bar.height",
                "appearance.title_bar.font",
                "appearance.title_bar.title_align",
                "appearance.title_bar.button_position",
                "appearance.title_bar.buttons",
                "appearance.title_bar.button_size",
                "appearance.title_bar.button_gap",
                "appearance.title_bar.button_padding",
                "appearance.title_bar.button_corner_radius",
                "appearance.title_bar.button_glyph",
                "appearance.title_bar.button_glyph_size",
                "appearance.title_bar.button_glyph_stroke",
                "appearance.title_bar.button_background",
            },
        },
        Section{
            .id = "tab-bar",
            .title = "Tab bar",
            .paths = {
                "appearance.tab_bar.visible",
                "appearance.tab_bar.hide_when_single",
                "appearance.tab_bar.style",
                "appearance.tab_bar.position",
                "appearance.tab_bar.height",
                "appearance.tab_bar.font",
                "appearance.tab_bar.title_format",
                "appearance.tab_bar.title_align",
                "appearance.tab_bar.padding",
                "appearance.tab_bar.tab_gap",
                "appearance.tab_bar.gap",
                "appearance.tab_bar.corner_radius",
                "appearance.tab_bar.max_tabs",
                "appearance.tab_bar.overflow",
            },
        },
    };
    return kSections;
  }

  const std::vector<Section>& inputSections() {
    static const std::vector<Section> kSections{
        Section{
            .id = "keyboard",
            .title = "Keyboard",
            .paths = {
                "input.keyboard.layout",
                "input.keyboard.variant",
                "input.keyboard.model",
                "input.keyboard.options",
                "input.keyboard.repeat_rate",
                "input.keyboard.repeat_delay",
                "input.keyboard.numlock_toggle",
                "input.keyboard.track_layout",
            },
            .tabId = "keyboard",
            .tabTitle = "Keyboard",
        },
        Section{
            .id = "pointer-focus",
            .title = "Pointer & focus",
            .paths = {
                "input.focus.follows_mouse",
                "input.focus.follows_mouse_max_scroll",
                "input.focus.hover_raises",
                "input.client_window_drag",
                "input.middle_click_paste",
                "input.mod_right_double_click",
                "input.window_drag_toggle",
            },
            .tabId = "pointer",
            .tabTitle = "Pointer & mouse",
        },
        Section{
            .id = "mouse",
            .title = "Mouse",
            .paths = {
                "input.mouse.sensitivity",
                "input.mouse.accel_profile",
                "input.mouse.natural_scroll",
                "input.mouse.left_handed",
                "input.mouse.scroll_button",
                "input.mouse.scroll_button_lock",
                "input.mouse.scroll_wheel_step",
            },
            .tabId = "pointer",
            .tabTitle = "Pointer & mouse",
        },
        Section{
            .id = "touchpad",
            .title = "Touchpad",
            .paths = {
                "input.touchpad.enabled",
                "input.touchpad.tap",
                "input.touchpad.tap_and_drag",
                "input.touchpad.drag_lock",
                "input.touchpad.natural_scroll",
                "input.touchpad.left_handed",
                "input.touchpad.disable_while_typing",
                "input.touchpad.disable_on_external_mouse",
                "input.touchpad.accel_profile",
                "input.touchpad.sensitivity",
                "input.touchpad.scroll_factor",
                "input.touchpad.scroll_method",
                "input.touchpad.click_method",
                "input.touchpad.tap_button_map",
            },
            .tabId = "touchpad",
            .tabTitle = "Touchpad",
        },
        Section{
            .id = "tablet",
            .title = "Tablet",
            .paths = {
                "input.tablet.calibration_matrix",
                "input.tablet.enabled",
                "input.tablet.left_handed",
                "input.tablet.map_to_focused_output",
                "input.tablet.map_to_focused_window",
                "input.tablet.map_to_output",
            },
            .tabId = "devices",
            .tabTitle = "Devices",
        },
        Section{
            .id = "touch",
            .title = "Touch",
            .paths = {
                "input.touch.enabled",
                "input.touch.map_to_output",
            },
            .tabId = "devices",
            .tabTitle = "Devices",
        },
        Section{
            .id = "cursor-behavior",
            .title = "Cursor behavior",
            .paths = {
                "input.cursor.hardware_cursor",
                "input.cursor.follows_focus",
                "input.cursor.hide_when_typing",
                "input.cursor.hide_on_touch",
                "input.cursor.hide_timeout_ms",
            },
            .tabId = "cursor",
            .tabTitle = "Cursor & scrolling",
        },
        Section{
            .id = "drag-edge-scroll",
            .title = "Drag edge scroll",
            .paths = {
                "input.drag_edge_scroll.enabled",
                "input.drag_edge_scroll.trigger_zone",
                "input.drag_edge_scroll.delay_ms",
                "input.drag_edge_scroll.max_speed",
            },
            .tabId = "cursor",
            .tabTitle = "Cursor & scrolling",
        },
    };
    return kSections;
  }

  const std::vector<Section>& layoutSections() {
    static const std::vector<Section> kSections{
        Section{
            .id = "layout",
            .title = "Layout",
            .paths = {
                "layout.mode",
                "layout.gap",
                "layout.client_maximize",
                "layout.extent_presets",
                "layout.new_exits_fullscreen",
            },
            .tabId = "layout",
            .tabTitle = "Layout",
        },
        Section{
            .id = "scrolling",
            .title = "Scrolling",
            .paths = {
                "layout.scrolling.center_underfull_strip",
                "layout.scrolling.center_focused",
                "layout.scrolling.center_on_overview_select",
                "layout.scrolling.default_extent_fraction",
            },
            .tabId = "layout",
            .tabTitle = "Layout",
        },
        Section{
            .id = "dwindle",
            .title = "Dwindle",
            .paths = {
                "layout.dwindle.preserve_split",
                "layout.dwindle.new_toward_cursor",
            },
            .tabId = "layout",
            .tabTitle = "Layout",
        },
        Section{
            .id = "master",
            .title = "Master",
            .paths = {
                "layout.master.position",
                "layout.master.default_width_fraction",
                "layout.master.new_on_top",
                "layout.master.new_becomes_master",
            },
            .tabId = "layout",
            .tabTitle = "Layout",
        },
        Section{
            .id = "stacking",
            .title = "Stacking",
            .paths = {
                "layout.stacking.drop_zones",
            },
            .tabId = "layout",
            .tabTitle = "Layout",
        },
        Section{
            .id = "tabs",
            .title = "Tabs",
            .paths = {
                "layout.tabs.default_display",
                "layout.tabs.new_tab_position",
                "layout.tabs.wrap_focus",
                "layout.tabs.scroll_switches_tabs",
                "layout.tabs.middle_click_closes",
            },
            .tabId = "layout",
            .tabTitle = "Layout",
        },
        Section{
            .id = "struts",
            .title = "Struts",
            .paths = {
                "layout.struts.left",
                "layout.struts.right",
                "layout.struts.top",
                "layout.struts.bottom",
            },
            .tabId = "layout",
            .tabTitle = "Layout",
        },
        Section{
            .id = "workspaces",
            .title = "Workspaces",
            .paths = {
                "workspaces.back_and_forth",
                "workspaces.empty_above",
            },
            .tabId = "workspaces",
            .tabTitle = "Workspaces",
        },
        Section{
            .id = "overview",
            .title = "Overview",
            .paths = {
                "overview.background_blur",
                "overview.zoom",
                "overview.scroll_factor_horizontal",
                "overview.scroll_factor_vertical",
                "overview.shortcuts",
                "overview.shortcut_keys",
                "overview.workspace_wallpaper",
            },
            .tabId = "workspaces",
            .tabTitle = "Workspaces",
        },
    };
    return kSections;
  }

  FieldMeta fieldMeta(std::string_view path) {
    const auto& appearance = appearanceMeta();
    if (const auto found = appearance.find(std::string(path)); found != appearance.end()) {
      return found->second;
    }
    const auto& input = inputMeta();
    if (const auto found = input.find(std::string(path)); found != input.end()) {
      return found->second;
    }
    const auto& layout = layoutMeta();
    if (const auto found = layout.find(std::string(path)); found != layout.end()) {
      return found->second;
    }
    const auto& hotCorners = hotCornerMeta();
    if (const auto found = hotCorners.find(std::string(path)); found != hotCorners.end()) {
      return found->second;
    }
    return autoMeta(path);
  }

  FieldMeta autoMeta(std::string_view path) {
    const std::size_t dot = path.rfind('.');
    const std::string_view leaf = dot == std::string_view::npos ? path : path.substr(dot + 1);
    return {
        .label = titleCase(leaf),
        .unit = autoUnit(path),
        .description = {},
    };
  }

  bool isEditableKind(schema::Kind kind) {
    switch (kind) {
    case schema::Kind::Bool:
    case schema::Kind::Int:
    case schema::Kind::Float:
    case schema::Kind::String:
    case schema::Kind::Enum:
      return true;
    default:
      return false;
    }
  }

  std::string_view ownerPage(std::string_view path) {
    if (path == "input.cursor.theme" || path == "input.cursor.size") {
      return "Cursors";
    }
    if (path == "appearance" || path.starts_with("appearance.")) {
      return "Appearance";
    }
    if (path == "input" || path.starts_with("input.")) {
      return "Input";
    }
    if (path == "layout" || path.starts_with("layout.") || path == "workspaces"
        || path.starts_with("workspaces.") || path == "overview" || path.starts_with("overview.")
        || path == "workspace" || path.starts_with("workspace.") || path.starts_with("workspace[")) {
      return "Layout";
    }
    if (path == "output" || path.starts_with("output.")) {
      return "Displays";
    }
    if (path == "keybinds" || path.starts_with("keybinds.")) {
      return "Keybinds";
    }
    if (path == "hot_corners" || path.starts_with("hot_corners.")) {
      return "Hot Corners";
    }
    if (path == "general.autostart") {
      return "Autostart";
    }
    const std::string_view generalLeaf =
        path.starts_with("general.") ? path.substr(std::string_view("general.").size()) : path;
    for (const std::string_view key :
         {"mod_key", "xwayland", "xwayland_native_resolution",
          "xwayland_xsettings", "nvidia_sync_workaround", "show_cheatsheet",
          "focus_on_activate", "attach_modal_dialogs", "honor_restored_maximize"}) {
      if (generalLeaf == key) {
        return "General";
      }
    }
    return {};
  }

  std::optional<std::string> readOnlyReason(std::string_view path, schema::Kind kind) {
    if (path == "colors" || path.starts_with("colors.")) {
      return "Theme-owned";
    }
    if (path == "include" || path.starts_with("include.") || path == "environment"
        || path.starts_with("environment.") || path == "drm" || path.starts_with("drm.")) {
      return "File/restart-managed";
    }
    if (path == "effects" || path.starts_with("effects.")) {
      return "Preset/file-managed";
    }
    if (path.starts_with("window_rule") || path.starts_with("layer_rule")
        || path.starts_with("scratchpad") || path.starts_with("security_context_rule")
        || path == "input.device" || path.starts_with("input.device.")
        || path.starts_with("input.device[") || path == "workspace"
        || path.starts_with("workspace.") || path.starts_with("workspace[")) {
      return "File-managed rule list";
    }
    if (path == "global_shortcuts" || path.starts_with("global_shortcuts.")) {
      return "Keybinds page";
    }
    if (const std::string_view owner = ownerPage(path); !owner.empty()) {
      return "Owned by " + std::string(owner);
    }
    if (kind == schema::Kind::Table || kind == schema::Kind::Map
        || kind == schema::Kind::ArrayOfTables) {
      return "Container";
    }
    if (!isEditableKind(kind)) {
      return "Unsupported type";
    }
    return std::nullopt;
  }

  std::string_view sectionTitle(std::string_view section) {
    static const std::unordered_map<std::string, std::string_view> kTitles{
        {"animation", "Animations"},
        {"appearance", "Appearance"},
        {"colors", "Colors"},
        {"drm", "DRM"},
        {"effects", "Effects"},
        {"environment", "Environment"},
        {"events", "Events"},
        {"general", "General"},
        {"global_shortcuts", "Global shortcuts"},
        {"hot_corners", "Hot corners"},
        {"include", "Includes"},
        {"input", "Input"},
        {"keybinds", "Keybinds"},
        {"layer_rule", "Layer rules"},
        {"layout", "Layout"},
        {"output", "Outputs"},
        {"overview", "Overview"},
        {"scratchpad", "Scratchpads"},
        {"screencast", "Screencast"},
        {"security_context_rule", "Security context rules"},
        {"window_rule", "Window rules"},
        {"workspace", "Workspace rules"},
        {"workspaces", "Workspaces"},
    };
    if (const auto found = kTitles.find(std::string(section)); found != kTitles.end()) {
      return found->second;
    }
    static std::unordered_map<std::string, std::string> fallback;
    const auto [it, inserted] = fallback.try_emplace(std::string(section), titleCase(section));
    (void)inserted;
    return it->second;
  }

  std::string_view advancedTabId(std::string_view section) {
    if (section == "animation") {
      return "animation";
    }
    if (section == "effects" || section == "colors") {
      return "effects";
    }
    if (section == "window_rule" || section == "layer_rule" || section == "scratchpad"
        || section == "security_context_rule") {
      return "rules";
    }
    if (section == "drm" || section == "environment" || section == "include" || section == "events"
        || section == "screencast" || section == "global_shortcuts") {
      return "system";
    }
    return "other";
  }

  SchemaCounts schemaCounts(const schema::Catalog& catalog) {
    SchemaCounts counts;
    counts.totalOptions = catalog.options.size();
    std::set<std::string> sections;
    for (const schema::Option& option : catalog.options) {
      if (schema::isContainer(option.kind)) {
        ++counts.containers;
      } else if (schema::isPlaceholderPath(option.path)) {
        ++counts.fileManagedPaths;
      } else if (isEditableKind(option.kind) && !readOnlyReason(option.path, option.kind).has_value()) {
        ++counts.editableLeaves;
      } else {
        ++counts.readOnlyLeaves;
      }
      const std::size_t dot = option.path.find('.');
      std::string section(option.path.substr(0, dot));
      if (section.ends_with("[]")) {
        section.resize(section.size() - 2);
      }
      if (!section.empty()) {
        sections.insert(std::move(section));
      }
    }
    counts.sections = sections.size();
    return counts;
  }

  bool matchesAdvancedQuery(
      std::string_view query, std::string_view section, const schema::Option& option
  ) {
    if (query.empty()) {
      return true;
    }
    if (containsInsensitive(sectionTitle(section), query) || containsInsensitive(section, query)) {
      return true;
    }
    const FieldMeta meta = fieldMeta(option.path);
    return containsInsensitive(meta.label, query) || containsInsensitive(option.path, query)
        || containsInsensitive(meta.description, query);
  }

} // namespace schema_meta
