#include "ui/context_menu.h"
#include "ui/d2d_shell.h"
#include "ui/ui_theme.h"

#include <algorithm>
#include <cmath>

namespace pr::ui {

namespace {
constexpr wchar_t kMenuClass[] = L"PeriRingContextMenuWnd";
bool g_menu_class_registered = false;
} // namespace

ContextMenu::~ContextMenu() { Close(); }

void ContextMenu::Show(const std::vector<MenuItem>& items, PrThemeMode theme, POINT anchor_screen) {
    Close();
    if (items.empty()) return;

    items_ = items;
    theme_ = theme;
    hover_index_ = -1;
    item_tops_.clear();
    item_heights_.clear();

    float y = 6.0f;
    for (const auto& item : items_) {
        item_tops_.push_back(y);
        float ih = item.separator ? 9.0f : 30.0f;
        item_heights_.push_back(ih);
        y += ih;
    }
    height_dip_ = y + 6.0f;
    width_dip_ = 240.0f;

    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!g_menu_class_registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = WndProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kMenuClass;
        RegisterClassExW(&wc);
        g_menu_class_registered = true;
    }

    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        kMenuClass, L"", WS_POPUP,
        0, 0, 1, 1, nullptr, nullptr, inst, this);
    if (!hwnd_) return;

    HMONITOR mon = MonitorFromPoint(anchor_screen, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    float scale = GetMonitorScaleAtPoint(anchor_screen);
    int px_w = static_cast<int>(std::ceil(width_dip_ * scale));
    int px_h = static_cast<int>(std::ceil(height_dip_ * scale));

    int x = anchor_screen.x;
    int y_pos = anchor_screen.y - px_h;
    if (x + px_w > mi.rcWork.right - 6) x = mi.rcWork.right - px_w - 6;
    if (x < mi.rcWork.left + 6) x = mi.rcWork.left + 6;
    if (y_pos < mi.rcWork.top + 6) y_pos = anchor_screen.y + 4;
    if (y_pos + px_h > mi.rcWork.bottom - 6) y_pos = mi.rcWork.bottom - px_h - 6;

    acrylic_active_ = ApplyDwmStyle(hwnd_, ResolveDarkTheme(theme_), true, true);
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y_pos, px_w, px_h, SWP_SHOWWINDOW);
    SetForegroundWindow(hwnd_);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void ContextMenu::Close() {
    tracking_mouse_ = false;
    surface_.Release();
    if (hwnd_) {
        HWND h = hwnd_;
        hwnd_ = nullptr;
        DestroyWindow(h);
    }
    items_.clear();
}

int ContextMenu::HitTest(float y_dip) const {
    for (size_t i = 0; i < items_.size(); ++i) {
        if (items_[i].separator || !items_[i].enabled) continue;
        if (y_dip >= item_tops_[i] && y_dip < item_tops_[i] + item_heights_[i]) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void ContextMenu::Paint(ID2D1RenderTarget* rt, float w, float h) {
    ThemePalette pal = GetPalette(theme_, acrylic_active_);
    ComPtr<ID2D1SolidColorBrush> brush;
    rt->CreateSolidColorBrush(pal.window_bg, brush.GetAddressOf());
    rt->Clear(pal.window_bg);

    brush->SetColor(pal.window_border);
    rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, w - 0.5f, h - 0.5f), 8.0f, 8.0f), brush.Get(), 1.0f);

    auto txt_fmt = D2DResources::Instance().CreateTextFormat(12.5f, DWRITE_FONT_WEIGHT_REGULAR,
                                                             DWRITE_TEXT_ALIGNMENT_LEADING,
                                                             DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    auto badge_fmt = D2DResources::Instance().CreateTextFormat(11.0f, DWRITE_FONT_WEIGHT_MEDIUM,
                                                               DWRITE_TEXT_ALIGNMENT_TRAILING,
                                                               DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    for (size_t i = 0; i < items_.size(); ++i) {
        const auto& it = items_[i];
        float top = item_tops_[i];
        float ih = item_heights_[i];
        if (it.separator) {
            brush->SetColor(pal.separator);
            rt->DrawLine(D2D1::Point2F(10.0f, top + ih * 0.5f), D2D1::Point2F(w - 10.0f, top + ih * 0.5f), brush.Get(), 1.0f);
            continue;
        }
        if (static_cast<int>(i) == hover_index_ && it.enabled) {
            brush->SetColor(pal.button_hover);
            rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(5.0f, top + 1.0f, w - 5.0f, top + ih - 1.0f), 5.0f, 5.0f), brush.Get());
        }
        if (it.checked) {
            brush->SetColor(pal.accent);
            DrawCheckGlyph(rt, D2D1::RectF(12.0f, top + 8.0f, 26.0f, top + ih - 8.0f), brush.Get());
        }
        brush->SetColor(it.enabled ? pal.text_primary : pal.text_muted);
        float text_right = it.badge.empty() ? (w - 12.0f) : (w - 64.0f);
        if (txt_fmt) {
            rt->DrawTextW(it.text.c_str(), static_cast<UINT32>(it.text.size()), txt_fmt.Get(),
                          D2D1::RectF(32.0f, top, text_right, top + ih), brush.Get());
        }
        if (!it.badge.empty() && badge_fmt) {
            brush->SetColor(pal.text_secondary);
            rt->DrawTextW(it.badge.c_str(), static_cast<UINT32>(it.badge.size()), badge_fmt.Get(),
                          D2D1::RectF(w - 64.0f, top, w - 12.0f, top + ih), brush.Get());
        }
    }
}

LRESULT CALLBACK ContextMenu::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<ContextMenu*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<ContextMenu*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            RECT crc{};
            GetClientRect(hwnd, &crc);
            int cw = std::max<int>(1, crc.right);
            int ch = std::max<int>(1, crc.bottom);
            float scale = GetWindowScale(hwnd);
            if (auto* rt = self->surface_.Begin(cw, ch, scale)) {
                self->Paint(rt, static_cast<float>(cw) / scale, static_cast<float>(ch) / scale);
                self->surface_.EndAndBlit(ps.hdc);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_MOUSEMOVE: {
            if (!self->tracking_mouse_) {
                TRACKMOUSEEVENT tme{};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                if (TrackMouseEvent(&tme)) self->tracking_mouse_ = true;
            }
            float scale = GetWindowScale(hwnd);
            float y = static_cast<float>(static_cast<short>(HIWORD(lp))) / scale;
            int idx = self->HitTest(y);
            if (idx != self->hover_index_) {
                self->hover_index_ = idx;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE: {
            self->tracking_mouse_ = false;
            if (self->hover_index_ != -1) {
                self->hover_index_ = -1;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            float scale = GetWindowScale(hwnd);
            float y = static_cast<float>(static_cast<short>(HIWORD(lp))) / scale;
            int idx = self->HitTest(y);
            std::function<void()> action;
            if (idx >= 0 && static_cast<size_t>(idx) < self->items_.size()) {
                action = self->items_[static_cast<size_t>(idx)].on_click;
            }
            self->Close();
            if (action) action();
            return 0;
        }
        case WM_KEYDOWN: {
            if (wp == VK_ESCAPE) { self->Close(); return 0; }
            if (wp == VK_DOWN || wp == VK_UP) {
                int n = static_cast<int>(self->items_.size());
                if (n > 0) {
                    int dir = (wp == VK_DOWN) ? 1 : -1;
                    int cur = self->hover_index_;
                    for (int step = 0; step < n; ++step) {
                        cur = (cur < 0) ? (dir > 0 ? 0 : n - 1) : (cur + dir + n) % n;
                        if (!self->items_[static_cast<size_t>(cur)].separator &&
                            self->items_[static_cast<size_t>(cur)].enabled) {
                            self->hover_index_ = cur;
                            InvalidateRect(hwnd, nullptr, FALSE);
                            break;
                        }
                    }
                }
                return 0;
            }
            if (wp == VK_RETURN || wp == VK_SPACE) {
                std::function<void()> action;
                if (self->hover_index_ >= 0 && static_cast<size_t>(self->hover_index_) < self->items_.size()) {
                    action = self->items_[static_cast<size_t>(self->hover_index_)].on_click;
                }
                self->Close();
                if (action) action();
                return 0;
            }
            break;
        }
        case WM_ACTIVATE:
            if (LOWORD(wp) == WA_INACTIVE) { self->Close(); return 0; }
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace pr::ui
