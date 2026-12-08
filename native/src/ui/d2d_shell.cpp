#include "ui/d2d_shell.h"
#include "i18n/i18n.h"

#include <dwmapi.h>
#include <algorithm>
#include <cmath>

namespace pr::ui {

namespace {
constexpr float kPi = 3.14159265358979323846f;
constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
constexpr DWORD kDwmwaWindowCornerPreference = 33;
constexpr DWORD kDwmwaSystemBackdropType = 38;
} // namespace

D2DResources& D2DResources::Instance() {
    static D2DResources inst;
    return inst;
}

bool D2DResources::EnsureInitialized() {
    if (d2d_factory_ && dwrite_factory_ && wic_factory_) return true;

    D2D1_FACTORY_OPTIONS opts{};
    if (!d2d_factory_) {
        HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                                       __uuidof(ID2D1Factory1),
                                       &opts,
                                       reinterpret_cast<void**>(d2d_factory_.GetAddressOf()));
        if (FAILED(hr)) return false;
    }
    if (!dwrite_factory_) {
        HRESULT hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
                                         __uuidof(IDWriteFactory),
                                         reinterpret_cast<IUnknown**>(dwrite_factory_.GetAddressOf()));
        if (FAILED(hr)) return false;
    }
    if (!wic_factory_) {
        HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(wic_factory_.GetAddressOf()));
        if (FAILED(hr)) return false;
    }
    return true;
}

void D2DResources::Shutdown() {
    wic_factory_.Reset();
    dwrite_factory_.Reset();
    d2d_factory_.Reset();
}

ComPtr<IDWriteTextFormat> D2DResources::CreateTextFormat(float size_dip,
                                                         DWRITE_FONT_WEIGHT weight,
                                                         DWRITE_TEXT_ALIGNMENT halign,
                                                         DWRITE_PARAGRAPH_ALIGNMENT valign,
                                                         bool /*mono_digits*/) {
    ComPtr<IDWriteTextFormat> fmt;
    if (!EnsureInitialized()) return fmt;

    static int has_segoe_variable = -1;
    if (has_segoe_variable < 0) {
        has_segoe_variable = 0;
        ComPtr<IDWriteFontCollection> sys_fonts;
        if (SUCCEEDED(dwrite_factory_->GetSystemFontCollection(sys_fonts.GetAddressOf(), FALSE)) && sys_fonts) {
            UINT32 idx = 0;
            BOOL exists = FALSE;
            if (SUCCEEDED(sys_fonts->FindFamilyName(L"Segoe UI Variable Text", &idx, &exists)) && exists) {
                has_segoe_variable = 1;
            }
        }
    }

    const wchar_t* font = (has_segoe_variable == 1) ? L"Segoe UI Variable Text" : L"Segoe UI";
    const wchar_t* locale = (i18n::CurrentLanguage() == i18n::Lang::EnUS) ? L"en-US" : L"zh-CN";
    dwrite_factory_->CreateTextFormat(
        font, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        size_dip, locale, fmt.GetAddressOf());
    if (fmt) {
        fmt->SetTextAlignment(halign);
        fmt->SetParagraphAlignment(valign);
        fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        ComPtr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(dwrite_factory_->CreateEllipsisTrimmingSign(fmt.Get(), ellipsis.GetAddressOf()))) {
            DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            fmt->SetTrimming(&trim, ellipsis.Get());
        }
    }
    return fmt;
}

// ---------------------------------------------------------------------------
// D2DSoftwareSurface: Zero-D3D11 software Direct2D into 32-bit alpha DIB
// ---------------------------------------------------------------------------
ID2D1DCRenderTarget* D2DSoftwareSurface::Begin(int width_px, int height_px, float scale) {
    width_px = std::max(1, width_px);
    height_px = std::max(1, height_px);
    if (!D2DResources::Instance().EnsureInitialized()) return nullptr;

    if (!rt_) {
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f, 96.0f,
            D2D1_RENDER_TARGET_USAGE_NONE,
            D2D1_FEATURE_LEVEL_DEFAULT);
        if (FAILED(D2DResources::Instance().Factory()->CreateDCRenderTarget(&props, rt_.GetAddressOf()))) {
            return nullptr;
        }
    }

    if (!mem_dc_ || !dib_ || width_px != width_px_ || height_px != height_px_) {
        if (mem_dc_ && old_bmp_) { SelectObject(mem_dc_, old_bmp_); old_bmp_ = nullptr; }
        if (dib_) { DeleteObject(dib_); dib_ = nullptr; }
        if (!mem_dc_) mem_dc_ = CreateCompatibleDC(nullptr);
        if (!mem_dc_) return nullptr;

        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = width_px;
        bi.bmiHeader.biHeight = -height_px; // top-down 32-bit BGRA
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        dib_ = CreateDIBSection(mem_dc_, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib_) return nullptr;
        old_bmp_ = SelectObject(mem_dc_, dib_);
        width_px_ = width_px;
        height_px_ = height_px;
    }

    RECT rc{0, 0, width_px_, height_px_};
    if (FAILED(rt_->BindDC(mem_dc_, &rc))) return nullptr;
    rt_->SetDpi(96.0f * scale, 96.0f * scale);
    rt_->BeginDraw();
    rt_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    return rt_.Get();
}

void D2DSoftwareSurface::EndAndBlit(HDC target_dc) {
    if (!rt_) return;
    HRESULT hr = rt_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        rt_.Reset();
        return;
    }
    if (target_dc && mem_dc_ && width_px_ > 0 && height_px_ > 0) {
        BitBlt(target_dc, 0, 0, width_px_, height_px_, mem_dc_, 0, 0, SRCCOPY);
    }
}

void D2DSoftwareSurface::Release() {
    rt_.Reset();
    if (mem_dc_ && old_bmp_) { SelectObject(mem_dc_, old_bmp_); old_bmp_ = nullptr; }
    if (dib_) { DeleteObject(dib_); dib_ = nullptr; }
    if (mem_dc_) { DeleteDC(mem_dc_); mem_dc_ = nullptr; }
    width_px_ = 0;
    height_px_ = 0;
}

bool ApplyDwmStyle(HWND hwnd, bool dark, bool rounded, bool acrylic) {
    if (!hwnd) return false;
    BOOL dark_val = dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &dark_val, sizeof(dark_val));
    if (rounded) {
        int corner = 2; // DWMWCP_ROUND
        DwmSetWindowAttribute(hwnd, kDwmwaWindowCornerPreference, &corner, sizeof(corner));
    }
    if (acrylic) {
        // Extend glass frame into entire client area so DWM blurs behind our alpha-blended software DIB
        MARGINS margins{-1, -1, -1, -1};
        DwmExtendFrameIntoClientArea(hwnd, &margins);
        int backdrop = 3; // DWMSBT_TRANSIENTWINDOW (Win11 real Acrylic blur)
        if (SUCCEEDED(DwmSetWindowAttribute(hwnd, kDwmwaSystemBackdropType, &backdrop, sizeof(backdrop)))) {
            return true;
        }
        int mica = 2; // Fallback to Mica if TransientWindow isn't supported
        if (SUCCEEDED(DwmSetWindowAttribute(hwnd, kDwmwaSystemBackdropType, &mica, sizeof(mica)))) {
            return true;
        }
    }
    return false;
}

void DrawFluentCard(ID2D1RenderTarget* rt,
                    D2D1_RECT_F rect,
                    float radius,
                    D2D1_COLOR_F fill,
                    bool dark,
                    float hover_t,
                    bool accent_ring,
                    D2D1_COLOR_F accent_col) {
    if (!rt) return;
    ComPtr<ID2D1SolidColorBrush> fill_b;
    // Slightly brighten/elevate card fill on hover
    D2D1_COLOR_F f = fill;
    if (hover_t > 0.001f) {
        float lift = dark ? 0.055f * hover_t : -0.025f * hover_t;
        f.r = std::clamp(f.r + lift, 0.0f, 1.0f);
        f.g = std::clamp(f.g + lift, 0.0f, 1.0f);
        f.b = std::clamp(f.b + lift, 0.0f, 1.0f);
        f.a = std::clamp(f.a + 0.08f * hover_t, 0.0f, 1.0f);
    }
    rt->CreateSolidColorBrush(f, fill_b.GetAddressOf());
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, radius, radius);
    rt->FillRoundedRectangle(rr, fill_b.Get());

    if (accent_ring) {
        ComPtr<ID2D1SolidColorBrush> ab;
        rt->CreateSolidColorBrush(accent_col, ab.GetAddressOf());
        rt->DrawRoundedRectangle(rr, ab.Get(), 1.5f);
        return;
    }

    // WinUI 3 ControlElevationBorderBrush: subtle specular highlight on top edge fading downward
    D2D1_GRADIENT_STOP stops[2];
    if (dark) {
        stops[0] = {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.13f + 0.06f * hover_t)};
        stops[1] = {0.25f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.055f + 0.03f * hover_t)};
    } else {
        stops[0] = {0.0f, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.055f + 0.03f * hover_t)};
        stops[1] = {0.85f, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.10f + 0.04f * hover_t)};
    }
    ComPtr<ID2D1GradientStopCollection> coll;
    if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 2, coll.GetAddressOf()))) {
        ComPtr<ID2D1LinearGradientBrush> gb;
        if (SUCCEEDED(rt->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top), D2D1::Point2F(rect.left, rect.bottom)),
                coll.Get(), gb.GetAddressOf()))) {
            rt->DrawRoundedRectangle(rr, gb.Get(), 1.0f);
        }
    }
}

float GetWindowScale(HWND hwnd) {
    UINT dpi = hwnd ? GetDpiForWindow(hwnd) : GetDpiForSystem();
    if (dpi == 0) dpi = 96;
    return std::max(1.0f, static_cast<float>(dpi) / 96.0f);
}

float GetMonitorScaleAtPoint(POINT pt) {
    using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    static GetDpiForMonitorFn get_dpi_for_monitor = []() -> GetDpiForMonitorFn {
        HMODULE shcore = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return shcore ? reinterpret_cast<GetDpiForMonitorFn>(reinterpret_cast<void*>(GetProcAddress(shcore, "GetDpiForMonitor"))) : nullptr;
    }();
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    if (mon && get_dpi_for_monitor) {
        UINT dx = 96, dy = 96;
        if (SUCCEEDED(get_dpi_for_monitor(mon, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy)) && dx > 0) {
            return std::max(1.0f, static_cast<float>(dx) / 96.0f);
        }
    }
    return GetWindowScale(nullptr);
}

int GetTaskbarTrayIconSize() {
    HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    UINT dpi = tray ? GetDpiForWindow(tray) : GetDpiForSystem();
    if (dpi == 0) dpi = 96;
    int sz = GetSystemMetricsForDpi(SM_CXSMICON, dpi);
    return std::clamp(sz, 16, 64);
}

bool AnimationsEnabled() {
    BOOL enabled = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0)) return enabled != FALSE;
    return true;
}

void DrawCircularArc(ID2D1RenderTarget* rt,
                     D2D1_POINT_2F center,
                     float radius,
                     float start_deg,
                     float sweep_deg,
                     ID2D1Brush* brush,
                     float stroke_width,
                     ID2D1StrokeStyle* stroke_style) {
    if (!rt || !brush || radius <= 0.1f || sweep_deg <= 0.01f) return;
    if (sweep_deg >= 359.5f) {
        rt->DrawEllipse(D2D1::Ellipse(center, radius, radius), brush, stroke_width, stroke_style);
        return;
    }
    auto* factory = D2DResources::Instance().Factory();
    if (!factory) return;

    ComPtr<ID2D1PathGeometry> geo;
    if (FAILED(factory->CreatePathGeometry(geo.GetAddressOf()))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(sink.GetAddressOf()))) return;

    float r0 = start_deg * kPi / 180.0f;
    float r1 = (start_deg + sweep_deg) * kPi / 180.0f;
    D2D1_POINT_2F p0{center.x + radius * std::cos(r0), center.y + radius * std::sin(r0)};
    D2D1_POINT_2F p1{center.x + radius * std::cos(r1), center.y + radius * std::sin(r1)};

    sink->BeginFigure(p0, D2D1_FIGURE_BEGIN_HOLLOW);
    D2D1_ARC_SEGMENT arc{};
    arc.point = p1;
    arc.size = D2D1::SizeF(radius, radius);
    arc.rotationAngle = 0.0f;
    arc.sweepDirection = D2D1_SWEEP_DIRECTION_CLOCKWISE;
    arc.arcSize = (sweep_deg > 180.0f) ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL;
    sink->AddArc(arc);
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    sink->Close();

    rt->DrawGeometry(geo.Get(), brush, stroke_width, stroke_style);
}

void DrawDeviceGlyph(ID2D1RenderTarget* rt, PrDeviceIcon icon, D2D1_RECT_F r, ID2D1Brush* brush, float s) {
    if (!rt || !brush) return;
    float cx = (r.left + r.right) * 0.5f;
    float cy = (r.top + r.bottom) * 0.5f;
    float w = r.right - r.left;
    float h = r.bottom - r.top;

    switch (icon) {
        case PR_ICON_MOUSE: {
            float mw = w * 0.56f, mh = h * 0.80f;
            D2D1_ROUNDED_RECT body{D2D1::RectF(cx - mw * 0.5f, cy - mh * 0.5f, cx + mw * 0.5f, cy + mh * 0.5f), mw * 0.48f, mw * 0.48f};
            rt->DrawRoundedRectangle(body, brush, s);
            rt->DrawLine(D2D1::Point2F(cx, cy - mh * 0.28f), D2D1::Point2F(cx, cy - mh * 0.05f), brush, s);
            break;
        }
        case PR_ICON_KEYBOARD: {
            float kw = w * 0.88f, kh = h * 0.54f;
            D2D1_ROUNDED_RECT body{D2D1::RectF(cx - kw * 0.5f, cy - kh * 0.5f, cx + kw * 0.5f, cy + kh * 0.5f), 2.5f, 2.5f};
            rt->DrawRoundedRectangle(body, brush, s);
            for (int row = 0; row < 2; ++row) {
                float y = cy - kh * 0.16f + row * (kh * 0.30f);
                for (int col = -2; col <= 2; ++col) {
                    float x = cx + col * (kw * 0.15f);
                    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), 0.9f, 0.9f), brush);
                }
            }
            break;
        }
        case PR_ICON_HEADSET: {
            float rad = std::min(w, h) * 0.36f;
            DrawCircularArc(rt, D2D1::Point2F(cx, cy + h * 0.04f), rad, 180.0f, 180.0f, brush, s);
            D2D1_ROUNDED_RECT left_cup{D2D1::RectF(cx - rad - s * 0.6f, cy, cx - rad + w * 0.16f, cy + h * 0.34f), 2.0f, 2.0f};
            D2D1_ROUNDED_RECT right_cup{D2D1::RectF(cx + rad - w * 0.16f, cy, cx + rad + s * 0.6f, cy + h * 0.34f), 2.0f, 2.0f};
            rt->DrawRoundedRectangle(left_cup, brush, s);
            rt->DrawRoundedRectangle(right_cup, brush, s);
            break;
        }
        case PR_ICON_EARBUDS: {
            float dx = w * 0.22f;
            rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx - dx, cy - h * 0.12f), w * 0.14f, h * 0.14f), brush, s);
            rt->DrawLine(D2D1::Point2F(cx - dx + w * 0.04f, cy + h * 0.02f), D2D1::Point2F(cx - dx + w * 0.04f, cy + h * 0.34f), brush, s);
            rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx + dx, cy - h * 0.12f), w * 0.14f, h * 0.14f), brush, s);
            rt->DrawLine(D2D1::Point2F(cx + dx - w * 0.04f, cy + h * 0.02f), D2D1::Point2F(cx + dx - w * 0.04f, cy + h * 0.34f), brush, s);
            break;
        }
        case PR_ICON_CONTROLLER: {
            float cw = w * 0.84f, ch = h * 0.54f;
            D2D1_ROUNDED_RECT body{D2D1::RectF(cx - cw * 0.5f, cy - ch * 0.45f, cx + cw * 0.5f, cy + ch * 0.55f), ch * 0.45f, ch * 0.45f};
            rt->DrawRoundedRectangle(body, brush, s);
            rt->DrawLine(D2D1::Point2F(cx - cw * 0.28f, cy + ch * 0.04f), D2D1::Point2F(cx - cw * 0.12f, cy + ch * 0.04f), brush, s);
            rt->DrawLine(D2D1::Point2F(cx - cw * 0.20f, cy - ch * 0.08f), D2D1::Point2F(cx - cw * 0.20f, cy + ch * 0.16f), brush, s);
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + cw * 0.18f, cy - ch * 0.02f), 1.2f, 1.2f), brush);
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + cw * 0.28f, cy + ch * 0.10f), 1.2f, 1.2f), brush);
            break;
        }
        case PR_ICON_STYLUS: {
            rt->DrawLine(D2D1::Point2F(cx - w * 0.28f, cy + h * 0.30f), D2D1::Point2F(cx + w * 0.30f, cy - h * 0.28f), brush, s * 1.4f);
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - w * 0.32f, cy + h * 0.34f), 1.3f, 1.3f), brush);
            break;
        }
        case PR_ICON_SPEAKER: {
            float sw = w * 0.54f, sh = h * 0.78f;
            D2D1_ROUNDED_RECT body{D2D1::RectF(cx - sw * 0.5f, cy - sh * 0.5f, cx + sw * 0.5f, cy + sh * 0.5f), 2.5f, 2.5f};
            rt->DrawRoundedRectangle(body, brush, s);
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy - sh * 0.22f), 1.2f, 1.2f), brush);
            rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy + sh * 0.16f), sw * 0.26f, sw * 0.26f), brush, s);
            break;
        }
        default: {
            float rad = std::min(w, h) * 0.30f;
            rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), brush, s);
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad * 0.35f, rad * 0.35f), brush);
            break;
        }
    }
}

void DrawLightningGlyph(ID2D1RenderTarget* rt, D2D1_RECT_F r, ID2D1Brush* brush) {
    auto* factory = D2DResources::Instance().Factory();
    if (!rt || !brush || !factory) return;
    ComPtr<ID2D1PathGeometry> geo;
    if (FAILED(factory->CreatePathGeometry(geo.GetAddressOf()))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(sink.GetAddressOf()))) return;

    float w = r.right - r.left, h = r.bottom - r.top;
    auto pt = [&](float fx, float fy) { return D2D1::Point2F(r.left + fx * w, r.top + fy * h); };
    sink->BeginFigure(pt(0.58f, 0.05f), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(pt(0.20f, 0.55f));
    sink->AddLine(pt(0.48f, 0.55f));
    sink->AddLine(pt(0.40f, 0.95f));
    sink->AddLine(pt(0.80f, 0.44f));
    sink->AddLine(pt(0.52f, 0.44f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    rt->FillGeometry(geo.Get(), brush);
}

void DrawPinGlyph(ID2D1RenderTarget* rt, D2D1_RECT_F r, ID2D1Brush* brush, bool filled) {
    if (!rt || !brush) return;
    float cx = (r.left + r.right) * 0.5f;
    float cy = (r.top + r.bottom) * 0.5f;
    float w = r.right - r.left, h = r.bottom - r.top;
    D2D1_ROUNDED_RECT head{D2D1::RectF(cx - w * 0.24f, cy - h * 0.36f, cx + w * 0.24f, cy + h * 0.04f), 2.5f, 2.5f};
    if (filled) rt->FillRoundedRectangle(head, brush);
    else rt->DrawRoundedRectangle(head, brush, 1.4f);
    rt->DrawLine(D2D1::Point2F(cx - w * 0.32f, cy + h * 0.06f), D2D1::Point2F(cx + w * 0.32f, cy + h * 0.06f), brush, 1.5f);
    rt->DrawLine(D2D1::Point2F(cx, cy + h * 0.06f), D2D1::Point2F(cx, cy + h * 0.40f), brush, 1.5f);
}

void DrawGearGlyph(ID2D1RenderTarget* rt, D2D1_RECT_F r, ID2D1Brush* brush) {
    if (!rt || !brush) return;
    float cx = (r.left + r.right) * 0.5f;
    float cy = (r.top + r.bottom) * 0.5f;
    float rad = std::min(r.right - r.left, r.bottom - r.top) * 0.32f;
    rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad * 0.55f, rad * 0.55f), brush, 1.4f);
    rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), brush, 1.4f);
    for (int i = 0; i < 6; ++i) {
        float a = i * (kPi / 3.0f);
        rt->DrawLine(D2D1::Point2F(cx + rad * 0.95f * std::cos(a), cy + rad * 0.95f * std::sin(a)),
                     D2D1::Point2F(cx + rad * 1.30f * std::cos(a), cy + rad * 1.30f * std::sin(a)), brush, 1.5f);
    }
}

void DrawRefreshGlyph(ID2D1RenderTarget* rt, D2D1_RECT_F r, ID2D1Brush* brush, float angle_deg) {
    if (!rt || !brush) return;
    float cx = (r.left + r.right) * 0.5f;
    float cy = (r.top + r.bottom) * 0.5f;
    float rad = std::min(r.right - r.left, r.bottom - r.top) * 0.34f;
    DrawCircularArc(rt, D2D1::Point2F(cx, cy), rad, -45.0f + angle_deg, 285.0f, brush, 1.6f);
    float tip_rad = (-45.0f + angle_deg) * kPi / 180.0f;
    float tx = cx + rad * std::cos(tip_rad);
    float ty = cy + rad * std::sin(tip_rad);
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(tx, ty), 1.8f, 1.8f), brush);
}

void DrawPowerGlyph(ID2D1RenderTarget* rt, D2D1_RECT_F r, ID2D1Brush* brush) {
    if (!rt || !brush) return;
    float cx = (r.left + r.right) * 0.5f;
    float cy = (r.top + r.bottom) * 0.5f;
    float rad = std::min(r.right - r.left, r.bottom - r.top) * 0.34f;
    DrawCircularArc(rt, D2D1::Point2F(cx, cy), rad, -55.0f, 290.0f, brush, 1.6f);
    rt->DrawLine(D2D1::Point2F(cx, cy - rad * 1.15f), D2D1::Point2F(cx, cy - rad * 0.1f), brush, 1.6f);
}

void DrawBackGlyph(ID2D1RenderTarget* rt, D2D1_RECT_F r, ID2D1Brush* brush) {
    if (!rt || !brush) return;
    float cx = (r.left + r.right) * 0.5f;
    float cy = (r.top + r.bottom) * 0.5f;
    float w = (r.right - r.left) * 0.34f;
    rt->DrawLine(D2D1::Point2F(cx + w, cy), D2D1::Point2F(cx - w, cy), brush, 1.6f);
    rt->DrawLine(D2D1::Point2F(cx - w, cy), D2D1::Point2F(cx - w * 0.2f, cy - w * 0.8f), brush, 1.6f);
    rt->DrawLine(D2D1::Point2F(cx - w, cy), D2D1::Point2F(cx - w * 0.2f, cy + w * 0.8f), brush, 1.6f);
}

void DrawChevronGlyph(ID2D1RenderTarget* rt, D2D1_RECT_F r, ID2D1Brush* brush, bool down) {
    if (!rt || !brush) return;
    float cx = (r.left + r.right) * 0.5f;
    float cy = (r.top + r.bottom) * 0.5f;
    float d = std::min(r.right - r.left, r.bottom - r.top) * 0.24f;
    if (down) {
        rt->DrawLine(D2D1::Point2F(cx - d, cy - d * 0.5f), D2D1::Point2F(cx, cy + d * 0.6f), brush, 1.5f);
        rt->DrawLine(D2D1::Point2F(cx, cy + d * 0.6f), D2D1::Point2F(cx + d, cy - d * 0.5f), brush, 1.5f);
    } else {
        rt->DrawLine(D2D1::Point2F(cx - d * 0.4f, cy - d), D2D1::Point2F(cx + d * 0.6f, cy), brush, 1.5f);
        rt->DrawLine(D2D1::Point2F(cx + d * 0.6f, cy), D2D1::Point2F(cx - d * 0.4f, cy + d), brush, 1.5f);
    }
}

void DrawCheckGlyph(ID2D1RenderTarget* rt, D2D1_RECT_F r, ID2D1Brush* brush) {
    if (!rt || !brush) return;
    float w = r.right - r.left, h = r.bottom - r.top;
    rt->DrawLine(D2D1::Point2F(r.left + w * 0.20f, r.top + h * 0.52f),
                 D2D1::Point2F(r.left + w * 0.42f, r.top + h * 0.74f), brush, 1.8f);
    rt->DrawLine(D2D1::Point2F(r.left + w * 0.42f, r.top + h * 0.74f),
                 D2D1::Point2F(r.left + w * 0.82f, r.top + h * 0.28f), brush, 1.8f);
}

bool SaveWicBitmapToPng(IWICBitmap* bitmap, const std::wstring& path) {
    auto* wic = D2DResources::Instance().Wic();
    if (!bitmap || !wic) return false;
    ComPtr<IWICStream> stream;
    if (FAILED(wic->CreateStream(stream.GetAddressOf()))) return false;
    if (FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) return false;
    ComPtr<IWICBitmapEncoder> encoder;
    if (FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.GetAddressOf()))) return false;
    if (FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) return false;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(encoder->CreateNewFrame(frame.GetAddressOf(), nullptr))) return false;
    if (FAILED(frame->Initialize(nullptr))) return false;
    UINT w = 0, h = 0;
    bitmap->GetSize(&w, &h);
    frame->SetSize(w, h);
    WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
    frame->SetPixelFormat(&pf);
    if (FAILED(frame->WriteSource(bitmap, nullptr))) return false;
    if (FAILED(frame->Commit())) return false;
    return SUCCEEDED(encoder->Commit());
}

} // namespace pr::ui
