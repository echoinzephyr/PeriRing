#pragma once

#include "periring_core.h"

#include <d2d1_1.h>
#include <windows.h>

#include <vector>

namespace pr::ui {

// Renders primary aggregated tray icon (Segmented / Concentric / DotRing)
HICON RenderAggregatedTrayIcon(const std::vector<PrDevice>& devices,
                               const PrPreferences& prefs,
                               bool has_error,
                               bool light_taskbar,
                               int size_px);

// Renders Octans-style independent numeric battery badge icon for a single pinned device
HICON RenderPinnedDeviceTrayIcon(const PrDevice& device,
                                 const PrPreferences& prefs,
                                 bool light_taskbar,
                                 int size_px);

// Shared Direct2D preview drawing inside settings style cards
void DrawTrayStylePreview(ID2D1RenderTarget* rt,
                          D2D1_RECT_F bounds,
                          PrTrayStyle style,
                          bool concentric_colors,
                          bool dark_surface);

} // namespace pr::ui
