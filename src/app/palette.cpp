#include "app/palette.h"

#include "render/core/color.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <optional>
#include <string>

namespace {

  Color parseOr(std::string_view text, Color fallback) {
    Color parsed;
    if (!text.empty() && tryParseHexColor(text, parsed)) {
      return parsed;
    }
    return fallback;
  }

  umbriel::Colors defaultColors() {
    return umbriel::Colors{
        .background = "#141419ff",
        .textPrimary = "#e8e8eaff",
        .textMuted = "#8a8a92ff",
        .accentPrimary = "#7aa3ffff",
        .accentSecondary = "#f5c96bff",
        .warning = "#f5c96bff",
        .error = "#ff6b6bff",
        .borderFocused = "#7aa3ffff",
        .borderUnfocused = "#292933ff",
        .backdrop = "#0000007f",
    };
  }

  Color containerColor(const Color& surface, const Color& onSurface, float amount) {
    Color tinted = lerpColor(surface, onSurface, amount);
    tinted.a = 1.0F;
    return tinted;
  }

} // namespace

namespace app {

  void installPalette(const umbriel::State& state) {
    const umbriel::Colors colors = state.colors.value_or(defaultColors());
    const Color fallbackSurface = rgbaHex(0x141419ff);

    const Color surface = parseOr(colors.background, fallbackSurface);
    const Color onSurface = parseOr(colors.textPrimary, rgbaHex(0xe8e8eaff));
    const Color onSurfaceVariant = parseOr(colors.textMuted, rgbaHex(0x8a8a92ff));
    const Color primary = parseOr(colors.accentPrimary, rgbaHex(0x7aa3ffff));
    const Color secondary = parseOr(colors.accentSecondary, rgbaHex(0xf5c96bff));
    const Color tertiary = parseOr(colors.warning, rgbaHex(0xf5c96bff));
    const Color error = parseOr(colors.error, rgbaHex(0xff6b6bff));
    const Color outlineVariant = parseOr(colors.borderUnfocused, rgbaHex(0x292933ff));

    Palette palette;
    palette.surface = surface;
    palette.onSurface = onSurface;
    palette.onSurfaceVariant = onSurfaceVariant;
    palette.primary = primary;
    palette.onPrimary = surface;
    palette.primaryContainer = containerColor(surface, primary, 0.24F);
    palette.onPrimaryContainer = onSurface;
    palette.secondary = secondary;
    palette.onSecondary = surface;
    palette.secondaryContainer = containerColor(surface, secondary, 0.20F);
    palette.onSecondaryContainer = onSurface;
    palette.tertiary = tertiary;
    palette.onTertiary = surface;
    palette.tertiaryContainer = containerColor(surface, tertiary, 0.20F);
    palette.onTertiaryContainer = onSurface;
    palette.error = error;
    palette.onError = surface;
    palette.errorContainer = containerColor(surface, error, 0.22F);
    palette.onErrorContainer = onSurface;
    palette.surfaceContainerLow = containerColor(surface, onSurface, 0.035F);
    palette.surfaceContainer = containerColor(surface, onSurface, 0.065F);
    palette.surfaceContainerHigh = containerColor(surface, onSurface, 0.10F);
    palette.surfaceContainerHighest = containerColor(surface, onSurface, 0.14F);
    palette.outlineVariant = outlineVariant;
    palette.shadow = rgba(0.0F, 0.0F, 0.0F, 0.65F);
    palette.scrim = rgba(0.0F, 0.0F, 0.0F, 0.55F);
    palette.hover = withAlpha(primary, 0.14F);
    palette.onHover = onSurface;
    setPalette(palette);
    setResolvedThemeLight(relativeLuminance(surface) > 0.5F);

    Style::setCornerRadiusScale(1.0F);
    Style::setButtonBordersEnabled(true);
    Style::setInputBordersEnabled(true);
    Style::setCardBordersEnabled(true);
    Style::setPopupShadowsEnabled(true);
    Style::setCloseButtonsEnabled(true);
    Style::setRtl(false);
  }

} // namespace app
