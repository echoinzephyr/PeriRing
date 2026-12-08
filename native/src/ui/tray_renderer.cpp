#include "ui/tray_renderer.h"
#include "ui/d2d_shell.h"
#include "ui/ui_theme.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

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

struct ConcentricSpec {
    size_t device_index;
    bool is_center_dot;
    float radius;
    float stroke_width;
    int battery;
    bool charging;
    bool low;
};

// Matches SegmentedRing.cs (v0.1.8) geometry exactly
std::vector<SegmentSpec> ComputeSegmentedLayout(const std::vector<PrDevice>& devices, const PrPreferences& prefs) {
    std::vector<SegmentSpec> out;
    size_t count = devices.size();
    if (count == 0) return out;

    auto make_seg = [&](const PrDevice& d, bool is_dot, float start, float sweep) {
        int val = EffectiveDisplayBattery(d, prefs.prefer_vendor_display);
        int thresh = EffectiveThreshold(d, prefs.low_battery_threshold);
        bool chg = d.connected && d.charging;
        bool low = !chg && val >= 0 && val <= thresh;
        float prog = (val >= 0) ? sweep * (std::clamp(val, 0, 100) / 100.0f) : 0.0f;
        out.push_back({start, sweep, prog, val, chg, low, is_dot});
    };

    if (count <= 5) {
        float sector = 360.0f / static_cast<float>(count);
        float gap = (count == 1) ? 26.0f : 34.0f;
        for (size_t i = 0; i < count; ++i) {
            make_seg(devices[i], false, -90.0f + static_cast<float>(i) * sector + gap * 0.5f, sector - gap);
        }
        return out;
    }

    constexpr float kDotWeight = 0.35f;
    size_t dots = count - 3;
    float arc_sector = 360.0f / (3.0f + static_cast<float>(dots) * kDotWeight);
    float dot_sector = arc_sector * kDotWeight;
    float arc_gap = std::min(34.0f, arc_sector * 0.6f);
    for (size_t i = 0; i < 3; ++i) {
        make_seg(devices[i], false, -90.0f + static_cast<float>(i) * arc_sector + arc_gap * 0.5f, arc_sector - arc_gap);
    }
    for (size_t i = 0; i < dots; ++i) {
        make_seg(devices[3 + i], true, -90.0f + 3.0f * arc_sector + (static_cast<float>(i) + 0.5f) * dot_sector, 0.0f);
    }
    return out;
}

// Matches ConcentricRing.cs (v0.1.8) radii & stroke widths exactly
std::vector<ConcentricSpec> ComputeConcentricLayout(const std::vector<PrDevice>& devices, const PrPreferences& prefs) {
    std::vector<ConcentricSpec> out;
    size_t count = devices.size();
    if (count == 0) return out;

    auto make_layer = [&](size_t idx, float radius, float stroke) {
        const auto& d = devices[idx];
        int val = EffectiveDisplayBattery(d, prefs.prefer_vendor_display);
        int thresh = EffectiveThreshold(d, prefs.low_battery_threshold);
        bool chg = d.connected && d.charging;
        bool low = !chg && val >= 0 && val <= thresh;
        out.push_back({idx, false, radius, stroke, val, chg, low});
    };

    if (count == 1) {
        make_layer(0, 12.6f, 4.4f);
        return out;
    }
    if (count == 2) {
        make_layer(0, 13.2f, 3.8f);
        make_layer(1, 5.8f, 3.8f);
        return out;
    }
    if (count == 3) {
        make_layer(0, 13.8f, 2.9f);
        make_layer(1, 8.8f, 2.9f);
        make_layer(2, 3.8f, 2.9f);
        return out;
    }

    make_layer(0, 13.8f, 2.6f);
    make_layer(1, 9.2f, 2.6f);
    make_layer(2, 4.8f, 2.6f);

    int min_ov = 101;
    bool any_low = false;
    bool any_chg = false;
    for (size_t i = 3; i < count; ++i) {
        const auto& d = devices[i];
        int val = EffectiveDisplayBattery(d, prefs.prefer_vendor_display);
        int thresh = EffectiveThreshold(d, prefs.low_battery_threshold);
        bool chg = d.connected && d.charging;
        if (val >= 0) {
            min_ov = std::min(min_ov, val);
            if (!chg && val <= thresh) any_low = true;
        }
        if (chg) any_chg = true;
    }
    out.push_back({3, true, 1.6f, 0.0f, min_ov <= 100 ? min_ov : -1, !any_low && any_chg, any_low});
    return out;
}

// Encode a lossless straight-alpha 32-bit BI_RGB icon via CreateIconFromResourceEx.
// Direct2D renders premultiplied BGRA (PBGRA), whereas Windows taskbar HICON expects
// straight (non-premultiplied) BGRA32 with an explicitly zeroed AND mask.
// Un-premultiplying eliminates the double-premultiplication dark halo / blur on Win11 taskbar.
HICON WicBitmapToHIcon(IWICBitmap* bitmap) {
    if (!bitmap) return nullptr;
    UINT w = 0, h = 0;
    bitmap->GetSize(&w, &h);
    if (w == 0 || h == 0 || w > 256 || h > 256) return nullptr;

    std::vector<uint8_t> pbgra(static_cast<size_t>(w) * h * 4);
    WICRect rc{0, 0, static_cast<INT>(w), static_cast<INT>(h)};
    if (FAILED(bitmap->CopyPixels(&rc, w * 4, static_cast<UINT>(pbgra.size()), pbgra.data()))) {
        return nullptr;
    }

    const size_t and_stride = ((w + 31u) / 32u) * 4u;
    const size_t and_size = and_stride * h;
    const size_t xor_size = static_cast<size_t>(w) * h * 4u;
    const size_t dib_size = sizeof(BITMAPINFOHEADER) + xor_size + and_size;

    std::vector<uint8_t> dib(dib_size, 0);
    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = static_cast<LONG>(w);
    bih.biHeight = static_cast<LONG>(h * 2); // XOR + AND mask
    bih.biPlanes = 1;
    bih.biBitCount = 32;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = static_cast<DWORD>(xor_size + and_size);
    std::memcpy(dib.data(), &bih, sizeof(bih));

    // Bottom-up DIB rows with un-premultiplied (straight alpha) BGRA32 pixels
    uint8_t* dst = dib.data() + sizeof(BITMAPINFOHEADER);
    for (UINT y = 0; y < h; ++y) {
        const uint8_t* src_row = pbgra.data() + static_cast<size_t>(h - 1 - y) * w * 4u;
        uint8_t* dst_row = dst + static_cast<size_t>(y) * w * 4u;
        for (UINT x = 0; x < w; ++x) {
            uint8_t b = src_row[x * 4 + 0];
            uint8_t g = src_row[x * 4 + 1];
            uint8_t r = src_row[x * 4 + 2];
            uint8_t a = src_row[x * 4 + 3];
            if (a == 0) {
                dst_row[x * 4 + 0] = 0;
                dst_row[x * 4 + 1] = 0;
                dst_row[x * 4 + 2] = 0;
                dst_row[x * 4 + 3] = 0;
            } else if (a == 255) {
                dst_row[x * 4 + 0] = b;
                dst_row[x * 4 + 1] = g;
                dst_row[x * 4 + 2] = r;
                dst_row[x * 4 + 3] = 255;
            } else {
                dst_row[x * 4 + 0] = static_cast<uint8_t>(std::min<unsigned>(255u, (static_cast<unsigned>(b) * 255u + a / 2u) / a));
                dst_row[x * 4 + 1] = static_cast<uint8_t>(std::min<unsigned>(255u, (static_cast<unsigned>(g) * 255u + a / 2u) / a));
                dst_row[x * 4 + 2] = static_cast<uint8_t>(std::min<unsigned>(255u, (static_cast<unsigned>(r) * 255u + a / 2u) / a));
                dst_row[x * 4 + 3] = a;
            }
        }
    }
    // AND mask bytes are already zeroed in dib

    return CreateIconFromResourceEx(
        dib.data(),
        static_cast<DWORD>(dib.size()),
        TRUE,
        0x00030000,
        static_cast<int>(w),
        static_cast<int>(h),
        LR_DEFAULTCOLOR);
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

    D2D1_COLOR_F fg = light_bg ? Rgba(25, 30, 35, 1.0f) : Rgba(246, 248, 250, 1.0f);
    D2D1_COLOR_F track_col = D2D1::ColorF(fg.r, fg.g, fg.b, light_bg ? (72.0f / 255.0f) : (76.0f / 255.0f));
    D2D1_COLOR_F low_col = Rgba(246, 87, 94, 1.0f);
    D2D1_COLOR_F chg_col = light_bg ? Rgba(22, 150, 106, 1.0f) : Rgba(74, 222, 155, 1.0f);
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
        auto layers = ComputeConcentricLayout(devices, prefs);
        if (layers.empty()) {
            brush->SetColor(D2D1::ColorF(fg.r, fg.g, fg.b, has_error ? (110.0f / 255.0f) : (145.0f / 255.0f)));
            rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 12.6f * u, 12.6f * u), brush.Get(), 4.0f * u);
        } else {
            for (const auto& layer : layers) {
                D2D1_COLOR_F base = prefs.concentric_color_rings
                                        ? ring_palette[std::min<size_t>(layer.device_index, 3)]
                                        : fg;
                D2D1_COLOR_F col = has_error ? D2D1::ColorF(fg.r, fg.g, fg.b, 110.0f / 255.0f)
                                             : (layer.low ? low_col : (layer.charging ? chg_col : base));
                if (layer.is_center_dot) {
                    if (has_error) continue;
                    brush->SetColor(col);
                    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), layer.radius * u, layer.radius * u), brush.Get());
                    continue;
                }
                D2D1_COLOR_F tbase = has_error ? fg : (prefs.concentric_color_rings ? base : fg);
                float ta = has_error ? (55.0f / 255.0f) : (prefs.concentric_color_rings ? (76.0f / 255.0f) : (74.0f / 255.0f));
                brush->SetColor(D2D1::ColorF(tbase.r, tbase.g, tbase.b, ta));
                rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), layer.radius * u, layer.radius * u), brush.Get(), layer.stroke_width * u);
                if (!has_error && layer.battery >= 0) {
                    brush->SetColor(col);
                    if (layer.battery >= 100) {
                        rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), layer.radius * u, layer.radius * u), brush.Get(), layer.stroke_width * u);
                    } else {
                        float sweep = 360.0f * (std::clamp(layer.battery, 0, 100) / 100.0f);
                        DrawCircularArc(rt, D2D1::Point2F(cx, cy), layer.radius * u, -90.0f, std::max(0.5f, sweep),
                                        brush.Get(), layer.stroke_width * u, round_cap.Get());
                    }
                }
            }
        }
    } else if (prefs.tray_style == PR_TRAY_DOT_RING) {
        constexpr float kRingR = 11.4f;
        D2D1_COLOR_F dim = D2D1::ColorF(fg.r, fg.g, fg.b, light_bg ? (62.0f / 255.0f) : (68.0f / 255.0f));

        if (has_error) {
            brush->SetColor(D2D1::ColorF(fg.r, fg.g, fg.b, 76.0f / 255.0f));
            for (int i = 0; i < 8; ++i) {
                float rad = (-90.0f + i * 45.0f) * kPi / 180.0f;
                float dx = cx + kRingR * u * std::cos(rad);
                float dy = cy + kRingR * u * std::sin(rad);
                rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dx, dy), 2.0f * u, 2.0f * u), brush.Get());
            }
        } else {
            int min_val = 101;
            bool lowest_chg = false;
            int lowest_thresh = prefs.low_battery_threshold;
            bool any_chg = false;
            for (const auto& d : devices) {
                int val = EffectiveDisplayBattery(d, prefs.prefer_vendor_display);
                int thresh = EffectiveThreshold(d, prefs.low_battery_threshold);
                bool chg = d.connected && d.charging;
                if (chg) any_chg = true;
                if (val < 0) continue;
                int clamped = std::clamp(val, 0, 100);
                if (clamped < min_val) {
                    min_val = clamped;
                    lowest_chg = chg;
                    lowest_thresh = thresh;
                } else if (clamped == min_val && !chg) {
                    lowest_chg = false;
                    lowest_thresh = std::max(lowest_thresh, thresh);
                }
            }

            if (min_val > 100) {
                brush->SetColor(D2D1::ColorF(fg.r, fg.g, fg.b, any_chg ? (68.0f / 255.0f) : (96.0f / 255.0f)));
                for (int i = 0; i < 8; ++i) {
                    float rad = (-90.0f + i * 45.0f) * kPi / 180.0f;
                    float dx = cx + kRingR * u * std::cos(rad);
                    float dy = cy + kRingR * u * std::sin(rad);
                    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dx, dy), 2.0f * u, 2.0f * u), brush.Get());
                }
                float core_r = any_chg ? 3.3f : 2.6f;
                brush->SetColor(any_chg ? chg_col : D2D1::ColorF(fg.r, fg.g, fg.b, 128.0f / 255.0f));
                rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), core_r * u, core_r * u), brush.Get());
            } else {
                D2D1_COLOR_F active = lowest_chg ? chg_col : (min_val <= lowest_thresh ? low_col : fg);
                float exact = static_cast<float>(min_val) / 100.0f * 8.0f;
                for (int i = 0; i < 8; ++i) {
                    float rad = (-90.0f + i * 45.0f) * kPi / 180.0f;
                    float dx = cx + kRingR * u * std::cos(rad);
                    float dy = cy + kRingR * u * std::sin(rad);
                    float frac = std::clamp(exact - static_cast<float>(i), 0.0f, 1.0f);
                    float r = 1.9f + frac * 1.2f;
                    if (frac > 0.02f) {
                        brush->SetColor(D2D1::ColorF(active.r, active.g, active.b, 0.26f + frac * 0.74f));
                    } else {
                        brush->SetColor(dim);
                    }
                    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dx, dy), r * u, r * u), brush.Get());
                }
                brush->SetColor(D2D1::ColorF(active.r, active.g, active.b, min_val == 0 ? (64.0f / 255.0f) : 1.0f));
                rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 3.3f * u, 3.3f * u), brush.Get());
            }
        }
    } else {
        // Segmented Ring (matches TrayIcon.cs / SegmentedRing.cs pixel-for-pixel)
        auto segs = ComputeSegmentedLayout(devices, prefs);
        if (segs.empty()) {
            brush->SetColor(D2D1::ColorF(fg.r, fg.g, fg.b, 145.0f / 255.0f));
            rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 13.75f * u, 13.75f * u), brush.Get(), 4.2f * u);
        } else {
            for (const auto& seg : segs) {
                D2D1_COLOR_F col = has_error ? D2D1::ColorF(fg.r, fg.g, fg.b, 130.0f / 255.0f)
                                             : (seg.charging ? chg_col : (seg.low ? low_col : fg));
                if (seg.is_dot) {
                    float rad = seg.start_deg * kPi / 180.0f;
                    float dx = cx + 13.75f * u * std::cos(rad);
                    float dy = cy + 13.75f * u * std::sin(rad);
                    float dot_r = (devices.size() > 12) ? 1.4f : 2.0f;
                    brush->SetColor(col);
                    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dx, dy), dot_r * u, dot_r * u), brush.Get());
                } else {
                    brush->SetColor(track_col);
                    DrawCircularArc(rt, D2D1::Point2F(cx, cy), 13.75f * u, seg.start_deg, seg.sweep_deg,
                                    brush.Get(), 4.2f * u, round_cap.Get());
                    if (!has_error && seg.battery >= 0) {
                        brush->SetColor(col);
                        DrawCircularArc(rt, D2D1::Point2F(cx, cy), 13.75f * u, seg.start_deg, std::max(0.5f, seg.progress_deg),
                                        brush.Get(), 4.2f * u, round_cap.Get());
                    }
                }
            }
        }
        if (!has_error) {
            // Signature center diamond (matches TrayIcon.cs: 9..23 => +/- 7.0u)
            ComPtr<ID2D1PathGeometry> diamond;
            if (SUCCEEDED(factory->CreatePathGeometry(diamond.GetAddressOf()))) {
                ComPtr<ID2D1GeometrySink> sink;
                if (SUCCEEDED(diamond->Open(sink.GetAddressOf()))) {
                    sink->BeginFigure(D2D1::Point2F(cx, cy - 7.0f * u), D2D1_FIGURE_BEGIN_FILLED);
                    sink->AddLine(D2D1::Point2F(cx + 7.0f * u, cy));
                    sink->AddLine(D2D1::Point2F(cx, cy + 7.0f * u));
                    sink->AddLine(D2D1::Point2F(cx - 7.0f * u, cy));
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

    D2D1_ROUNDED_RECT bg_rr{D2D1::RectF(1.0f * u, 1.5f * u, fsz - 1.0f * u, fsz - 1.5f * u), 5.5f * u, 5.5f * u};
    rt->FillRoundedRectangle(bg_rr, brush.Get());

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
