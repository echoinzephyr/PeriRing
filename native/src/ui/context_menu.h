#pragma once

#include "periring_core.h"
#include "ui/d2d_shell.h"

#include <windows.h>

#include <functional>
#include <string>
#include <vector>

namespace pr::ui {

struct MenuItem {
    std::wstring text;
    std::wstring badge;
    bool separator = false;
    bool checked = false;
    bool enabled = true;
    std::function<void()> on_click;
};

class ContextMenu {
public:
    ContextMenu() = default;
    ~ContextMenu();

    void Show(const std::vector<MenuItem>& items, PrThemeMode theme, POINT anchor_screen);
    void Close();
    bool IsOpen() const { return hwnd_ != nullptr; }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    void Paint(ID2D1RenderTarget* rt, float w, float h);
    int HitTest(float y_dip) const;

    HWND hwnd_ = nullptr;
    D2DSoftwareSurface surface_;
    std::vector<MenuItem> items_;
    std::vector<float> item_tops_;
    std::vector<float> item_heights_;
    PrThemeMode theme_ = PR_THEME_SYSTEM;
    bool acrylic_active_ = false;
    float width_dip_ = 236.0f;
    float height_dip_ = 120.0f;
    int hover_index_ = -1;
    bool tracking_mouse_ = false;
};

} // namespace pr::ui
