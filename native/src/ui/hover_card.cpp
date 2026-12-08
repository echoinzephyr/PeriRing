#include "ui/hover_card.h"
#include "i18n/i18n.h"
#include "ui/d2d_shell.h"
#include "ui/ui_theme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace pr::ui {

namespace {
constexpr wchar_t kHoverClass[] = L"PeriRingHoverCardWnd";
bool g_hover_class_registered = false;

std::wstring DeviceDisplayName(const PrDevice& d) {
    return i18n::Utf8ToWide(d.alias[0] ? d.alias : d.name);
}

std::wstring DeviceLevelLabel(const PrDevice& d, bool prefer_vendor) {
    std::wstring s;
    if (d.level_description[0]) {
        s = i18n::Utf8ToWide(d.level_description);
    } else {
        int val = EffectiveDisplayBattery(d, prefer_vendor);
        if (val >= 0) {
            wchar_t buf[16];
            std::swprintf(buf, 16, L"%d%%", val);
            s = buf;
        } else {
            s = L"--";
        }
    }
    if (d.is_cached) s += i18n::Tr(i18n::StrKey::TooltipLastSuffix);
    return s;
}
} // namespace

HoverCard::~HoverCard() { DestroyResources(); }

bool HoverCard::EnsureWindow() {
    if (hwnd_) return true;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!g_hover_class_registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = WndProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kHoverClass;
        RegisterClassExW(&wc);
        g_hover_class_registered = true;
    }
    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kHoverClass, L"", WS_POPUP,
        0, 0, 1, 1, nullptr, nullptr, inst, this);
    return hwnd_ != nullptr;
}

void HoverCard::ComputeSize(const std::vector<PrDevice>& devices, float& out_w, float& out_h) const {
    if (devices.empty()) {
        out_w = 240.0f;
        out_h = 46.0f;
        return;
    }
    out_w = 296.0f;
    float total_h = 20.0f;
    for (size_t i = 0; i < devices.size(); ++i) {
        bool has_tws = (devices[i].secondary_battery >= 0 || devices[i].case_battery >= 0);
        total_h += has_tws ? 40.0f : 28.0f;
        if (i + 1 < devices.size()) total_h += 6.0f;
    }
    out_h = std::min(520.0f, total_h);
}

void HoverCard::Show(const std::vector<PrDevice>& tray_devices, const PrPreferences& prefs, POINT anchor_screen) {
    devices_ = tray_devices;
    prefs_ = prefs;
    anchor_screen_ = anchor_screen;
    if (!EnsureWindow()) return;

    ComputeSize(devices_, width_dip_, height_dip_);
    HMONITOR mon = MonitorFromPoint(anchor_screen, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    float scale = GetMonitorScaleAtPoint(anchor_screen);
    int px_w = static_cast<int>(std::ceil(width_dip_ * scale));
    int px_h = static_cast<int>(std::ceil(height_dip_ * scale));

    int x = std::clamp(static_cast<int>(anchor_screen.x - px_w / 2),
                       static_cast<int>(mi.rcWork.left + 8),
                       static_cast<int>(mi.rcWork.right - px_w - 8));
    int y = mi.rcWork.bottom - px_h - 10;
    if (anchor_screen.y <= mi.rcWork.top + 8) y = mi.rcWork.top + 10;

    acrylic_active_ = ApplyDwmStyle(hwnd_, ResolveDarkTheme(prefs_.theme), true, true);
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, px_w, px_h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(hwnd_, nullptr, FALSE);
    visible_ = true;
}

void HoverCard::UpdateIfVisible(const std::vector<PrDevice>& tray_devices, const PrPreferences& prefs) {
    if (!visible_ || !hwnd_) return;
    Show(tray_devices, prefs, anchor_screen_);
}

void HoverCard::Hide() {
    if (hwnd_ && visible_) ShowWindow(hwnd_, SW_HIDE);
    visible_ = false;
}

void HoverCard::DestroyResources() {
    visible_ = false;
    surface_.Release();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

void HoverCard::Paint(ID2D1RenderTarget* rt, float w, float h, bool use_acrylic) {
    ThemePalette pal = GetPalette(prefs_.theme, use_acrylic);
    ComPtr<ID2D1SolidColorBrush> brush;
    rt->CreateSolidColorBrush(pal.window_bg, brush.GetAddressOf());

    rt->Clear(pal.window_bg);

    brush->SetColor(pal.window_border);
    rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, w - 0.5f, h - 0.5f), 8.0f, 8.0f), brush.Get(), 1.0f);

    auto name_fmt = D2DResources::Instance().CreateTextFormat(12.5f, DWRITE_FONT_WEIGHT_MEDIUM,
                                                              DWRITE_TEXT_ALIGNMENT_LEADING,
                                                              DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    auto val_fmt = D2DResources::Instance().CreateTextFormat(12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                                             DWRITE_TEXT_ALIGNMENT_TRAILING,
                                                             DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    auto sub_fmt = D2DResources::Instance().CreateTextFormat(10.5f, DWRITE_FONT_WEIGHT_REGULAR,
                                                             DWRITE_TEXT_ALIGNMENT_LEADING,
                                                             DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    if (devices_.empty()) {
        brush->SetColor(pal.text_secondary);
        DrawDeviceGlyph(rt, PR_ICON_GENERIC, D2D1::RectF(12, h * 0.5f - 8, 28, h * 0.5f + 8), brush.Get(), 1.4f);
        const wchar_t* txt = i18n::Tr(i18n::StrKey::NoOnlineDevicesHover);
        if (name_fmt) rt->DrawTextW(txt, static_cast<UINT32>(std::wcslen(txt)), name_fmt.Get(),
                                    D2D1::RectF(36, 0, w - 12, h), brush.Get());
        return;
    }

    float y = 10.0f;
    for (size_t i = 0; i < devices_.size(); ++i) {
        const auto& d = devices_[i];
        bool has_tws = (d.secondary_battery >= 0 || d.case_battery >= 0);
        float row_h = has_tws ? 40.0f : 28.0f;
        if (y + row_h > h - 22.0f && i + 1 < devices_.size()) {
            size_t remaining = devices_.size() - i;
            wchar_t more[48];
            std::swprintf(more, 48,
                          i18n::CurrentLanguage() == i18n::Lang::ZhCN ? L"还有 %zu 台设备" : L"+%zu more devices",
                          remaining);
            brush->SetColor(pal.text_muted);
            if (sub_fmt) {
                rt->DrawTextW(more, static_cast<UINT32>(std::wcslen(more)), sub_fmt.Get(),
                              D2D1::RectF(14.0f, y, w - 14.0f, h - 6.0f), brush.Get());
            }
            break;
        }
        int val = EffectiveDisplayBattery(d, prefs_.prefer_vendor_display);
        int thresh = EffectiveThreshold(d, prefs_.low_battery_threshold);
        bool chg = d.connected && d.charging;
        bool low = val >= 0 && val <= thresh && !chg;

        brush->SetColor(d.is_cached ? pal.text_muted : pal.text_secondary);
        DrawDeviceGlyph(rt, EffectiveIcon(d), D2D1::RectF(12, y + 6, 28, y + 22), brush.Get(), 1.45f);

        std::wstring dname = DeviceDisplayName(d);
        brush->SetColor(d.is_cached ? pal.text_secondary : pal.text_primary);
        if (name_fmt) {
            rt->DrawTextW(dname.c_str(), static_cast<UINT32>(dname.size()), name_fmt.Get(),
                          D2D1::RectF(36, y + 2, w - 124, y + 24), brush.Get());
        }

        float bx0 = w - 118.0f, bx1 = w - 70.0f, by0 = y + 11.0f, by1 = y + 16.5f;
        brush->SetColor(pal.track);
        rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx0, by0, bx1, by1), 2.75f, 2.75f), brush.Get());
        if (val >= 0) {
            float fw = std::max(4.0f, (bx1 - bx0) * (std::clamp(val, 0, 100) / 100.0f));
            brush->SetColor(low ? pal.low_battery : (chg ? pal.charging : pal.accent));
            rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx0, by0, bx0 + fw, by1), 2.75f, 2.75f), brush.Get());
        }

        if (chg) {
            brush->SetColor(pal.charging);
            DrawLightningGlyph(rt, D2D1::RectF(w - 66.0f, y + 7.5f, w - 55.0f, y + 20.5f), brush.Get());
        }
        std::wstring lvl = DeviceLevelLabel(d, prefs_.prefer_vendor_display);
        brush->SetColor(low ? pal.low_battery : (chg ? pal.charging : (d.is_cached ? pal.text_secondary : pal.text_primary)));
        if (val_fmt) {
            rt->DrawTextW(lvl.c_str(), static_cast<UINT32>(lvl.size()), val_fmt.Get(),
                          D2D1::RectF(w - 64.0f, y + 2, w - 12.0f, y + 24), brush.Get());
        }

        if (has_tws && sub_fmt) {
            wchar_t sub[96];
            std::swprintf(sub, 96, i18n::Tr(i18n::StrKey::DetailEarbudsLRC),
                          std::max(0, d.battery), std::max(0, d.secondary_battery), std::max(0, d.case_battery));
            brush->SetColor(pal.text_muted);
            rt->DrawTextW(sub, static_cast<UINT32>(std::wcslen(sub)), sub_fmt.Get(),
                          D2D1::RectF(36, y + 23, w - 12, y + 39), brush.Get());
        }

        y += row_h + 6.0f;
    }
}

bool HoverCard::CaptureToPng(const std::vector<PrDevice>& tray_devices,
                             const PrPreferences& prefs,
                             const std::wstring& out_path) {
    if (!D2DResources::Instance().EnsureInitialized()) return false;
    devices_ = tray_devices;
    prefs_ = prefs;
    float w = 0, h = 0;
    ComputeSize(devices_, w, h);
    float scale = 2.0f;
    UINT pw = static_cast<UINT>(std::ceil(w * scale));
    UINT ph = static_cast<UINT>(std::ceil(h * scale));

    ComPtr<IWICBitmap> bmp;
    if (FAILED(D2DResources::Instance().Wic()->CreateBitmap(
            pw, ph, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, bmp.GetAddressOf()))) {
        return false;
    }
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f * scale, 96.0f * scale);
    ComPtr<ID2D1RenderTarget> rt;
    if (FAILED(D2DResources::Instance().Factory()->CreateWicBitmapRenderTarget(bmp.Get(), props, rt.GetAddressOf()))) {
        return false;
    }
    rt->BeginDraw();
    rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    Paint(rt.Get(), w, h, false);
    rt->EndDraw();
    return SaveWicBitmapToPng(bmp.Get(), out_path);
}

LRESULT CALLBACK HoverCard::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<HoverCard*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<HoverCard*>(cs->lpCreateParams);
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
                self->Paint(rt, static_cast<float>(cw) / scale, static_cast<float>(ch) / scale, self->acrylic_active_);
                self->surface_.EndAndBlit(ps.hdc);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace pr::ui
