#include "ui/tray_renderer.h"
#include "ui/d2d_shell.h"
#include "ui/ui_theme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace pr::ui {

namespace {

constexpr float kPi = 3.14159265358979323846f;

struct SegmentSpec {
    float start_deg;
    float sweep_deg;
    float progress_deg;
    int battery;
    bool charging;
    bool low;
    bool is_dot;
};

std::vector<SegmentSpec> ComputeSegmentedLayout(const std::vector<PrDevice>& devices, const PrPreferences& prefs) {
    std::vector<SegmentSpec> out;
    if (devices.empty()) return out;

    size_t count = devices.size();
    size_t arc_count = (count <= 5) ? count : 3;
    float gap = (arc_count == 1) ? 0.0f : 18.0f;
    float total_arc_span = (count <= 5) ? 360.0f : 250.0f;
    float per_sweep = (total_arc_span - gap * static_cast<float>(arc_count)) / static_cast<float>(arc_count);

    for (size_t i = 0; i < arc_count; ++i) {
        const auto& d = devices[i];
        int val = EffectiveDisplayBattery(d, prefs.prefer_vendor_display);
        int thresh = EffectiveThreshold(d, prefs.low_battery_threshold);
        float start = -90.0f + static_cast<float>(i) * (per_sweep + gap) + (arc_count > 1 ? gap * 0.5f : 0.0f);
        float prog = (val >= 0) ? per_sweep * (std::clamp(val, 0, 100) / 100.0f) : 0.0f;
        out.push_back({start, per_sweep, prog, val, d.connected && d.charging, val >= 0 && val <= thresh && !d.charging, false});
    }

    if (count > 5) {
        size_t dots = std::min<size_t>(count - 3, 6);
        float dot_start = -90.0f + 260.0f;
        float dot_step = 90.0f / static_cast<float>(std::max<size_t>(1, dots));
        for (size_t i = 0; i < dots; ++i) {
            const auto& d = devices[3 + i];
            int val = EffectiveDisplayBattery(d, prefs.prefer_vendor_display);
            int thresh = EffectiveThreshold(d, prefs.low_battery_threshold);
            out.push_back({dot_start + dot_step * (static_cast<float>(i) + 0.5f), 0, 0, val,
                           d.connected && d.charging, val >= 0 && val <= thresh && !d.charging, true});
        }
    }
    return out;
}

HICON WicBitmapToHIcon(IWICBitmap* bitmap) {
    if (!bitmap) return nullptr;
    UINT w = 0, h = 0;
    bitmap->GetSize(&w, &h);
    if (w == 0 || h == 0) return nullptr;

    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = static_cast<LONG>(w);
    bi.bV5Height = -static_cast<LONG>(h); // top-down DIB
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP color_bmp = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, hdc);
    if (!color_bmp || !bits) {
        if (color_bmp) DeleteObject(color_bmp);
        return nullptr;
    }

    WICRect rc{0, 0, static_cast<INT>(w), static_cast<INT>(h)};
    HRESULT hr = bitmap->CopyPixels(&rc, w * 4, w * h * 4, static_cast<BYTE*>(bits));
    if (FAILED(hr)) {
        DeleteObject(color_bmp);
        return nullptr;
    }

    HBITMAP mask_bmp = CreateBitmap(static_cast<int>(w), static_cast<int>(h), 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmMask = mask_bmp;
    ii.hbmColor = color_bmp;
    HICON hicon = CreateIconIndirect(&ii);

    DeleteObject(color_bmp);
    DeleteObject(mask_bmp);
    return hicon;
}

void DrawAggregatedCore(ID2D1RenderTarget* rt,
                        D2D1_RECT_F bounds,
                        const std::vector<PrDevice>& devices,
                        const PrPreferences& prefs,
                        bool has_error,
                        bool light_bg) {
    auto* factory = D2DResources::Instance().Factory();
    if (!rt || !factory) return;

    float size = std::min(bounds.right - bounds.left, bounds.bottom - bounds.top);
    float cx = (bounds.left + bounds.right) * 0.5f;
    float cy = (bounds.top + bounds.bottom) * 0.5f;
    float u = size / 32.0f;

    D2D1_COLOR_F fg = light_bg ? Rgba(26, 30, 36, 1.0f) : Rgba(246, 248, 250, 1.0f);
    D2D1_COLOR_F track_col = light_bg ? Rgba(26, 30, 36, 0.28f) : Rgba(246, 248, 250, 0.28f);
    D2D1_COLOR_F low_col = Rgba(246, 87, 94, 1.0f);
    D2D1_COLOR_F chg_col = light_bg ? Rgba(20, 150, 104, 1.0f) : Rgba(74, 222, 155, 1.0f);
    D2D1_COLOR_F ring_palette[4] = {
        light_bg ? Rgba(22, 148, 106) : Rgba(86, 217, 165),
        light_bg ? Rgba(26, 118, 210) : Rgba(76, 185, 255),
        light_bg ? Rgba(208, 128, 16) : Rgba(255, 198, 72),
        light_bg ? Rgba(126, 87, 194) : Rgba(192, 152, 255)
    };

    D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND);
    ComPtr<ID2D1StrokeStyle> round_cap;
    factory->CreateStrokeStyle(props, nullptr, 0, round_cap.GetAddressOf());

    ComPtr<ID2D1SolidColorBrush> brush;
    rt->CreateSolidColorBrush(fg, brush.GetAddressOf());

    if (prefs.tray_style == PR_TRAY_CONCENTRIC) {
        if (devices.empty()) {
            brush->SetColor(D2D1::ColorF(fg.r, fg.g, fg.b, 0.55f));
            rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 12.2f * u, 12.2f * u), brush.Get(), 3.6f * u);
        } else {
            size_t ring_count = std::min<size_t>(devices.size(), 3);
            const float radii[3] = {13.2f, 8.8f, 4.6f};
            const float widths[3] = {ring_count == 1 ? 4.0f : 2.9f, 2.7f, 2.4f};
            for (size_t i = 0; i < ring_count; ++i) {
                const auto& d = devices[i];
                int val = EffectiveDisplayBattery(d, prefs.prefer_vendor_display);
                int thresh = EffectiveThreshold(d, prefs.low_battery_threshold);
                bool low = val >= 0 && val <= thresh && !d.charging;
                bool chg = d.connected && d.charging;
                D2D1_COLOR_F base = prefs.concentric_color_rings ? ring_palette[i] : fg;
                D2D1_COLOR_F col = has_error ? D2D1::ColorF(fg.r, fg.g, fg.b, 0.45f)
                                             : (low ? low_col : (chg ? chg_col : base));
                brush->SetColor(D2D1::ColorF(base.r, base.g, base.b, 0.28f));
                rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), radii[i] * u, radii[i] * u), brush.Get(), widths[i] * u);
                if (!has_error && val >= 0) {
                    brush->SetColor(col);
                    float sweep = 360.0f * (std::clamp(val, 0, 100) / 100.0f);
                    DrawCircularArc(rt, D2D1::Point2F(cx, cy), radii[i] * u, -90.0f, std::max(4.0f, sweep),
                                    brush.Get(), widths[i] * u, round_cap.Get());
                }
            }
            if (devices.size() > 3 && !has_error) {
                brush->SetColor(prefs.concentric_color_rings ? ring_palette[3] : fg);
                rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 1.8f * u, 1.8f * u), brush.Get());
            }
        }
    } else if (prefs.tray_style == PR_TRAY_DOT_RING) {
        int min_val = 100;
        bool any_val = false;
        bool any_chg = false;
        bool any_low = false;
        for (const auto& d : devices) {
            int val = EffectiveDisplayBattery(d, prefs.prefer_vendor_display);
            int thresh = EffectiveThreshold(d, prefs.low_battery_threshold);
            if (d.connected && d.charging) any_chg = true;
            if (val >= 0) {
                any_val = true;
                min_val = std::min(min_val, val);
                if (val <= thresh && !d.charging) any_low = true;
            }
        }
        int lit = any_val ? std::clamp(static_cast<int>(std::lround(min_val * 8.0 / 100.0)), 1, 8) : 0;
        D2D1_COLOR_F active = any_low ? low_col : (any_chg ? chg_col : fg);
        for (int i = 0; i < 8; ++i) {
            float rad = (-90.0f + i * 45.0f) * kPi / 180.0f;
            float dx = cx + 11.8f * u * std::cos(rad);
            float dy = cy + 11.8f * u * std::sin(rad);
            brush->SetColor((!has_error && i < lit) ? active : track_col);
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dx, dy), 2.5f * u, 2.5f * u), brush.Get());
        }
        if (!has_error) {
            brush->SetColor(any_val ? active : D2D1::ColorF(fg.r, fg.g, fg.b, 0.55f));
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 3.6f * u, 3.6f * u), brush.Get());
        }
    } else {
        // Segmented Ring (default signature look)
        auto segs = ComputeSegmentedLayout(devices, prefs);
        if (segs.empty()) {
            brush->SetColor(D2D1::ColorF(fg.r, fg.g, fg.b, 0.55f));
            rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 13.0f * u, 13.0f * u), brush.Get(), 3.8f * u);
        } else {
            for (const auto& seg : segs) {
                D2D1_COLOR_F col = has_error ? D2D1::ColorF(fg.r, fg.g, fg.b, 0.45f)
                                             : (seg.charging ? chg_col : (seg.low ? low_col : fg));
                if (seg.is_dot) {
                    float rad = seg.start_deg * kPi / 180.0f;
                    float dx = cx + 13.0f * u * std::cos(rad);
                    float dy = cy + 13.0f * u * std::sin(rad);
                    brush->SetColor(col);
                    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dx, dy), 1.9f * u, 1.9f * u), brush.Get());
                } else {
                    brush->SetColor(track_col);
                    DrawCircularArc(rt, D2D1::Point2F(cx, cy), 13.0f * u, seg.start_deg, seg.sweep_deg,
                                    brush.Get(), 3.8f * u, round_cap.Get());
                    if (!has_error && seg.battery >= 0) {
                        brush->SetColor(col);
                        DrawCircularArc(rt, D2D1::Point2F(cx, cy), 13.0f * u, seg.start_deg, std::max(4.0f, seg.progress_deg),
                                        brush.Get(), 3.8f * u, round_cap.Get());
                    }
                }
            }
        }
        if (!has_error) {
            // Signature center diamond
            ComPtr<ID2D1PathGeometry> diamond;
            if (SUCCEEDED(factory->CreatePathGeometry(diamond.GetAddressOf()))) {
                ComPtr<ID2D1GeometrySink> sink;
                if (SUCCEEDED(diamond->Open(sink.GetAddressOf()))) {
                    sink->BeginFigure(D2D1::Point2F(cx, cy - 5.5f * u), D2D1_FIGURE_BEGIN_FILLED);
                    sink->AddLine(D2D1::Point2F(cx + 5.5f * u, cy));
                    sink->AddLine(D2D1::Point2F(cx, cy + 5.5f * u));
                    sink->AddLine(D2D1::Point2F(cx - 5.5f * u, cy));
                    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    sink->Close();
                    brush->SetColor(fg);
                    rt->FillGeometry(diamond.Get(), brush.Get());
                }
            }
        }
    }

    if (has_error) {
        brush->SetColor(low_col);
        auto fmt = D2DResources::Instance().CreateTextFormat(14.0f * u, DWRITE_FONT_WEIGHT_BOLD,
                                                             DWRITE_TEXT_ALIGNMENT_CENTER,
                                                             DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        if (fmt) {
            rt->DrawTextW(L"!", 1, fmt.Get(), bounds, brush.Get());
        }
    }
}

} // namespace

HICON RenderAggregatedTrayIcon(const std::vector<PrDevice>& devices,
                               const PrPreferences& prefs,
                               bool has_error,
                               bool light_taskbar,
                               int size_px) {
    if (!D2DResources::Instance().EnsureInitialized()) return nullptr;
    int sz = std::clamp(size_px, 16, 64);

    ComPtr<IWICBitmap> bmp;
    if (FAILED(D2DResources::Instance().Wic()->CreateBitmap(
            sz, sz, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, bmp.GetAddressOf()))) {
        return nullptr;
    }

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    ComPtr<ID2D1RenderTarget> rt;
    if (FAILED(D2DResources::Instance().Factory()->CreateWicBitmapRenderTarget(bmp.Get(), props, rt.GetAddressOf()))) {
        return nullptr;
    }

    rt->BeginDraw();
    rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    rt->Clear(D2D1::ColorF(0, 0, 0, 0));
    DrawAggregatedCore(rt.Get(), D2D1::RectF(0, 0, static_cast<float>(sz), static_cast<float>(sz)),
                       devices, prefs, has_error, light_taskbar);
    rt->EndDraw();

    return WicBitmapToHIcon(bmp.Get());
}

HICON RenderPinnedDeviceTrayIcon(const PrDevice& device,
                                 const PrPreferences& prefs,
                                 bool light_taskbar,
                                 int size_px) {
    if (!D2DResources::Instance().EnsureInitialized()) return nullptr;
    int sz = std::clamp(size_px, 16, 64);
    float fsz = static_cast<float>(sz);
    float u = fsz / 32.0f;

    ComPtr<IWICBitmap> bmp;
    if (FAILED(D2DResources::Instance().Wic()->CreateBitmap(
            sz, sz, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, bmp.GetAddressOf()))) {
        return nullptr;
    }

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    ComPtr<ID2D1RenderTarget> rt;
    if (FAILED(D2DResources::Instance().Factory()->CreateWicBitmapRenderTarget(bmp.Get(), props, rt.GetAddressOf()))) {
        return nullptr;
    }

    int val = EffectiveDisplayBattery(device, prefs.prefer_vendor_display);
    int thresh = EffectiveThreshold(device, prefs.low_battery_threshold);
    bool present = DeviceIsPresent(device);
    bool charging = device.connected && device.charging;
    bool low = present && val >= 0 && val <= thresh && !charging;

    D2D1_COLOR_F fg = light_taskbar ? Rgba(24, 28, 34, 1.0f) : Rgba(248, 250, 252, 1.0f);
    D2D1_COLOR_F chg_col = light_taskbar ? Rgba(16, 152, 102, 1.0f) : Rgba(74, 222, 155, 1.0f);
    D2D1_COLOR_F low_col = Rgba(246, 87, 94, 1.0f);
    D2D1_COLOR_F accent = light_taskbar ? Rgba(20, 146, 122, 1.0f) : Rgba(74, 204, 178, 1.0f);
    D2D1_COLOR_F pill_bg = light_taskbar ? Rgba(0, 0, 0, 0.08f) : Rgba(255, 255, 255, 0.11f);
    D2D1_COLOR_F bar_track = light_taskbar ? Rgba(0, 0, 0, 0.22f) : Rgba(255, 255, 255, 0.24f);

    D2D1_COLOR_F num_col = !present ? D2D1::ColorF(fg.r, fg.g, fg.b, 0.48f)
                                    : (low ? low_col : (charging ? chg_col : fg));
    D2D1_COLOR_F bar_col = !present ? D2D1::ColorF(fg.r, fg.g, fg.b, 0.35f)
                                    : (low ? low_col : (charging ? chg_col : accent));

    ComPtr<ID2D1SolidColorBrush> brush;
    rt->CreateSolidColorBrush(pill_bg, brush.GetAddressOf());

    rt->BeginDraw();
    rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    rt->Clear(D2D1::ColorF(0, 0, 0, 0));

    // Subtle rounded badge background
    D2D1_ROUNDED_RECT bg_rr{D2D1::RectF(1.0f * u, 1.5f * u, fsz - 1.0f * u, fsz - 1.5f * u), 5.5f * u, 5.5f * u};
    rt->FillRoundedRectangle(bg_rr, brush.Get());

    // Bold crisp numeric text (e.g. "78", "100", "--")
    wchar_t text[8];
    if (val >= 0 && present) {
        std::swprintf(text, 8, L"%d", std::clamp(val, 0, 100));
    } else {
        std::wcscpy(text, L"--");
    }
    float font_sz = (val >= 100) ? (14.5f * u) : (18.5f * u);
    auto fmt = D2DResources::Instance().CreateTextFormat(font_sz, DWRITE_FONT_WEIGHT_BOLD,
                                                         DWRITE_TEXT_ALIGNMENT_CENTER,
                                                         DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (fmt) {
        brush->SetColor(num_col);
        D2D1_RECT_F text_rc = D2D1::RectF(0.0f, 1.0f * u, fsz, fsz - 7.0f * u);
        rt->DrawTextW(text, static_cast<UINT32>(std::wcslen(text)), fmt.Get(), text_rc, brush.Get());
    }

    // Bottom crisp battery level progress bar
    float bar_x0 = 4.0f * u;
    float bar_x1 = fsz - 4.0f * u;
    float bar_y0 = fsz - 6.5f * u;
    float bar_y1 = fsz - 3.2f * u;
    brush->SetColor(bar_track);
    rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bar_x0, bar_y0, bar_x1, bar_y1), 1.6f * u, 1.6f * u), brush.Get());

    if (val >= 0 && present) {
        float fill_w = std::max(2.5f * u, (bar_x1 - bar_x0) * (std::clamp(val, 0, 100) / 100.0f));
        brush->SetColor(bar_col);
        rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bar_x0, bar_y0, bar_x0 + fill_w, bar_y1), 1.6f * u, 1.6f * u), brush.Get());
    }

    rt->EndDraw();
    return WicBitmapToHIcon(bmp.Get());
}

void DrawTrayStylePreview(ID2D1RenderTarget* rt,
                          D2D1_RECT_F bounds,
                          PrTrayStyle style,
                          bool concentric_colors,
                          bool dark_surface) {
    PrPreferences p{};
    p.tray_style = style;
    p.concentric_color_rings = concentric_colors;
    p.low_battery_threshold = 20;
    p.prefer_vendor_display = false;

    std::vector<PrDevice> sample(3);
    sample[0].connected = true; sample[0].battery = 82; sample[0].gauge = 82; sample[0].vendor_display = -1;
    sample[1].connected = true; sample[1].battery = 60; sample[1].gauge = 60; sample[1].vendor_display = -1; sample[1].charging = true;
    sample[2].connected = true; sample[2].battery = 16; sample[2].gauge = 16; sample[2].vendor_display = -1;

    DrawAggregatedCore(rt, bounds, sample, p, false, !dark_surface);
}

} // namespace pr::ui
