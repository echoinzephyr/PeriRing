#pragma once

#include "periring_core.h"

#include <d2d1_1.h>
#include <windows.h>

namespace pr::ui {

struct ThemePalette {
    bool dark = true;
    D2D1_COLOR_F window_bg;
    D2D1_COLOR_F window_border;
    D2D1_COLOR_F card_bg;
    D2D1_COLOR_F card_hover;
    D2D1_COLOR_F card_border;
    D2D1_COLOR_F text_primary;
    D2D1_COLOR_F text_secondary;
    D2D1_COLOR_F text_muted;
    D2D1_COLOR_F accent;
    D2D1_COLOR_F accent_soft;
    D2D1_COLOR_F charging;
    D2D1_COLOR_F charging_soft;
    D2D1_COLOR_F low_battery;
    D2D1_COLOR_F low_soft;
    D2D1_COLOR_F track;
    D2D1_COLOR_F separator;
    D2D1_COLOR_F chip_bg;
    D2D1_COLOR_F button_bg;
    D2D1_COLOR_F button_hover;
};

inline bool IsSystemAppsLightTheme() {
    DWORD val = 0;
    DWORD sz = sizeof(val);
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &val, &sz) == ERROR_SUCCESS) {
        return val == 1;
    }
    return false;
}

inline bool IsTaskbarLightTheme() {
    DWORD val = 0;
    DWORD sz = sizeof(val);
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &val, &sz) == ERROR_SUCCESS) {
        return val == 1;
    }
    return false;
}

inline bool ResolveDarkTheme(PrThemeMode mode) {
    if (mode == PR_THEME_DARK) return true;
    if (mode == PR_THEME_LIGHT) return false;
    return !IsSystemAppsLightTheme();
}

inline D2D1_COLOR_F Rgba(uint8_t r, uint8_t g, uint8_t b, float a = 1.0f) {
    return D2D1::ColorF(r / 255.0f, g / 255.0f, b / 255.0f, a);
}

inline ThemePalette GetPalette(PrThemeMode mode, bool acrylic = false) {
    bool dark = ResolveDarkTheme(mode);
    ThemePalette p{};
    p.dark = dark;
    if (dark) {
        p.window_bg      = acrylic ? Rgba(22, 24, 28, 0.36f) : Rgba(24, 25, 28, 0.96f);
        p.window_border  = Rgba(255, 255, 255, 0.13f);
        p.card_bg        = acrylic ? Rgba(46, 49, 56, 0.54f) : Rgba(36, 38, 43, 0.92f);
        p.card_hover     = acrylic ? Rgba(62, 66, 75, 0.68f) : Rgba(46, 49, 56, 0.96f);
        p.card_border    = Rgba(255, 255, 255, 0.09f);
        p.text_primary   = Rgba(246, 248, 252, 1.0f);
        p.text_secondary = Rgba(184, 190, 202, 1.0f);
        p.text_muted     = Rgba(134, 142, 156, 1.0f);
        p.accent         = Rgba(74, 204, 178, 1.0f);
        p.accent_soft    = Rgba(74, 204, 178, 0.22f);
        p.charging       = Rgba(74, 222, 155, 1.0f);
        p.charging_soft  = Rgba(74, 222, 155, 0.18f);
        p.low_battery    = Rgba(248, 102, 108, 1.0f);
        p.low_soft       = Rgba(248, 102, 108, 0.18f);
        p.track          = Rgba(255, 255, 255, 0.15f);
        p.separator      = Rgba(255, 255, 255, 0.10f);
        p.chip_bg        = Rgba(255, 255, 255, 0.10f);
        p.button_bg      = Rgba(255, 255, 255, 0.08f);
        p.button_hover   = Rgba(255, 255, 255, 0.16f);
    } else {
        p.window_bg      = acrylic ? Rgba(246, 248, 252, 0.44f) : Rgba(247, 248, 250, 0.97f);
        p.window_border  = Rgba(0, 0, 0, 0.11f);
        p.card_bg        = acrylic ? Rgba(255, 255, 255, 0.68f) : Rgba(255, 255, 255, 0.96f);
        p.card_hover     = acrylic ? Rgba(255, 255, 255, 0.86f) : Rgba(240, 243, 248, 0.98f);
        p.card_border    = Rgba(0, 0, 0, 0.08f);
        p.text_primary   = Rgba(20, 24, 30, 1.0f);
        p.text_secondary = Rgba(86, 94, 108, 1.0f);
        p.text_muted     = Rgba(128, 136, 150, 1.0f);
        p.accent         = Rgba(20, 146, 122, 1.0f);
        p.accent_soft    = Rgba(20, 146, 122, 0.15f);
        p.charging       = Rgba(22, 150, 104, 1.0f);
        p.charging_soft  = Rgba(22, 150, 104, 0.15f);
        p.low_battery    = Rgba(216, 58, 66, 1.0f);
        p.low_soft       = Rgba(216, 58, 66, 0.13f);
        p.track          = Rgba(0, 0, 0, 0.11f);
        p.separator      = Rgba(0, 0, 0, 0.09f);
        p.chip_bg        = Rgba(0, 0, 0, 0.07f);
        p.button_bg      = Rgba(0, 0, 0, 0.055f);
        p.button_hover   = Rgba(0, 0, 0, 0.11f);
    }
    return p;
}

inline int EffectiveDisplayBattery(const PrDevice& d, bool prefer_vendor) {
    if (prefer_vendor && d.vendor_display >= 0) return d.vendor_display;
    if (d.battery >= 0) return d.battery;
    if (d.gauge >= 0) return d.gauge;
    return -1;
}

inline bool DeviceIsPresent(const PrDevice& d) {
    return d.connected || (d.is_cached && d.receiver_present);
}

inline bool DeviceCanShow(const PrDevice& d) {
    return DeviceIsPresent(d) && (d.battery >= 0 || d.gauge >= 0 || d.charging);
}

inline int EffectiveThreshold(const PrDevice& d, int global_threshold) {
    return (d.custom_low_threshold >= 10 && d.custom_low_threshold <= 50) ? d.custom_low_threshold : global_threshold;
}

inline PrDeviceIcon EffectiveIcon(const PrDevice& d) {
    return d.custom_icon != PR_ICON_AUTO ? d.custom_icon : d.auto_icon;
}

} // namespace pr::ui
