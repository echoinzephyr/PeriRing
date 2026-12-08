#pragma once

#include "periring_core.h"
#include "ui/ui_theme.h"

#include <d2d1_1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <windows.h>
#include <wrl/client.h>

#include <string>

namespace pr::ui {

using Microsoft::WRL::ComPtr;

class D2DResources {
public:
    static D2DResources& Instance();

    bool EnsureInitialized();
    void Shutdown();

    ID2D1Factory1* Factory() const { return d2d_factory_.Get(); }
    IDWriteFactory* DWrite() const { return dwrite_factory_.Get(); }
    IWICImagingFactory* Wic() const { return wic_factory_.Get(); }

    ComPtr<IDWriteTextFormat> CreateTextFormat(float size_dip,
                                               DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_REGULAR,
                                               DWRITE_TEXT_ALIGNMENT halign = DWRITE_TEXT_ALIGNMENT_LEADING,
                                               DWRITE_PARAGRAPH_ALIGNMENT valign = DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                                               bool mono_digits = false);

private:
    D2DResources() = default;
    ComPtr<ID2D1Factory1> d2d_factory_;
    ComPtr<IDWriteFactory> dwrite_factory_;
    ComPtr<IWICImagingFactory> wic_factory_;
};

// Pure-software 32-bit premultiplied BGRA Direct2D surface.
// NEVER loads d3d11.dll / dxgi.dll / GPU user-mode drivers (keeps RAM < 5 MB),
// while preserving full per-pixel alpha for genuine Windows 11 DWM Acrylic blur!
class D2DSoftwareSurface {
public:
    D2DSoftwareSurface() = default;
    ~D2DSoftwareSurface() { Release(); }

    D2DSoftwareSurface(const D2DSoftwareSurface&) = delete;
    D2DSoftwareSurface& operator=(const D2DSoftwareSurface&) = delete;

    ID2D1DCRenderTarget* Begin(int width_px, int height_px, float scale);
    void EndAndBlit(HDC target_dc);
    void Release();

private:
    HDC mem_dc_ = nullptr;
    HBITMAP dib_ = nullptr;
    HGDIOBJ old_bmp_ = nullptr;
    ComPtr<ID2D1DCRenderTarget> rt_;
    int width_px_ = 0;
    int height_px_ = 0;
};

// DWM window styling helpers. Returns true if Win11 native Acrylic/Mica backdrop is active.
bool ApplyDwmStyle(HWND hwnd, bool dark, bool rounded = true, bool acrylic = true);
float GetWindowScale(HWND hwnd);
float GetMonitorScaleAtPoint(POINT pt);
int GetTaskbarTrayIconSize();
bool AnimationsEnabled();

// Fluent elevation card with subtle top specular border (WinUI 3 ControlElevationBorderBrush)
void DrawFluentCard(ID2D1RenderTarget* rt,
                    D2D1_RECT_F rect,
                    float radius,
                    D2D1_COLOR_F fill,
                    bool dark,
                    float hover_t = 0.0f,
                    bool accent_ring = false,
                    D2D1_COLOR_F accent_col = {});

// Crisp vector icons drawn purely in Direct2D (works identically on Win10 and Win11)
void DrawDeviceGlyph(ID2D1RenderTarget* rt, PrDeviceIcon icon, D2D1_RECT_F rect, ID2D1Brush* brush, float stroke = 1.5f);
void DrawLightningGlyph(ID2D1RenderTarget* rt, D2D1_RECT_F rect, ID2D1Brush* brush);
void DrawPinGlyph(ID2D1RenderTarget* rt, D2D1_RECT_F rect, ID2D1Brush* brush, bool filled);
void DrawGearGlyph(ID2D1RenderTarget* rt, D2D1_RECT_F rect, ID2D1Brush* brush);
void DrawRefreshGlyph(ID2D1RenderTarget* rt, D2D1_RECT_F rect, ID2D1Brush* brush, float angle_deg = 0.0f);
void DrawPowerGlyph(ID2D1RenderTarget* rt, D2D1_RECT_F rect, ID2D1Brush* brush);
void DrawBackGlyph(ID2D1RenderTarget* rt, D2D1_RECT_F rect, ID2D1Brush* brush);
void DrawChevronGlyph(ID2D1RenderTarget* rt, D2D1_RECT_F rect, ID2D1Brush* brush, bool down);
void DrawCheckGlyph(ID2D1RenderTarget* rt, D2D1_RECT_F rect, ID2D1Brush* brush);

// Helper to draw a circular arc using PathGeometry
void DrawCircularArc(ID2D1RenderTarget* rt,
                     D2D1_POINT_2F center,
                     float radius,
                     float start_deg,
                     float sweep_deg,
                     ID2D1Brush* brush,
                     float stroke_width,
                     ID2D1StrokeStyle* stroke_style = nullptr);

// Save a WIC bitmap to PNG (used for --capture-ui visual verification)
bool SaveWicBitmapToPng(IWICBitmap* bitmap, const std::wstring& path);

} // namespace pr::ui
