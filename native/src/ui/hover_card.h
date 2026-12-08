#pragma once

#include "periring_core.h"
#include "ui/d2d_shell.h"

#include <windows.h>

#include <string>
#include <vector>

namespace pr::ui {

class HoverCard {
public:
    HoverCard() = default;
    ~HoverCard();

    void Show(const std::vector<PrDevice>& tray_devices, const PrPreferences& prefs, POINT anchor_screen);
    void UpdateIfVisible(const std::vector<PrDevice>& tray_devices, const PrPreferences& prefs);
    void Hide();
    void DestroyResources();
    bool IsVisible() const { return visible_; }

    bool CaptureToPng(const std::vector<PrDevice>& tray_devices,
                      const PrPreferences& prefs,
                      const std::wstring& out_path);

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    bool EnsureWindow();
    void ComputeSize(const std::vector<PrDevice>& devices, float& out_w, float& out_h) const;
    void Paint(ID2D1RenderTarget* rt, float w, float h, bool use_acrylic);

    HWND hwnd_ = nullptr;
    D2DSoftwareSurface surface_;
    std::vector<PrDevice> devices_;
    PrPreferences prefs_{};
    bool visible_ = false;
    bool acrylic_active_ = false;
    POINT anchor_screen_{0, 0};
    float width_dip_ = 260.0f;
    float height_dip_ = 64.0f;
};

} // namespace pr::ui
