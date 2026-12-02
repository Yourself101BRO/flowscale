#include "gfx/Hud.h"
#include "util/Log.h"
#include <d2d1_1.h>
#include <dwrite.h>
#include <wincodec.h>

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")

namespace fs {

bool Hud::Init(Device& dev, uint32_t width, uint32_t height, DXGI_FORMAT fmt) {
    dev_ = &dev; w_ = width; h_ = height;

    ThrowIfFailed(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                                    factory_.GetAddressOf()), "D2D1CreateFactory");

    // D2D shares the D3D11 device via DXGI.
    CPtr<IDXGIDevice> dxgiDev;
    ThrowIfFailed(dev.Dev()->QueryInterface(IID_PPV_ARGS(dxgiDev.GetAddressOf())), "QI dxgidevice");
    ThrowIfFailed(factory_->CreateDevice(dxgiDev.Get(), d2dDev_.GetAddressOf()), "D2D CreateDevice");
    ThrowIfFailed(d2dDev_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE,
                                               ctx_.GetAddressOf()), "D2D CreateDeviceContext");

    ThrowIfFailed(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                      reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf())),
                  "DWriteCreateFactory");

    ThrowIfFailed(dwrite_->CreateTextFormat(L"Segoe UI", nullptr,
                 DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
                 DWRITE_FONT_STRETCH_NORMAL, 26.0f, L"en-us", fmtBig_.GetAddressOf()), "TextFormat big");
    ThrowIfFailed(dwrite_->CreateTextFormat(L"Segoe UI", nullptr,
                 DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                 DWRITE_FONT_STRETCH_NORMAL, 14.0f, L"en-us", fmtSmall_.GetAddressOf()), "TextFormat small");
    ThrowIfFailed(dwrite_->CreateTextFormat(L"Segoe UI", nullptr,
                 DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
                 DWRITE_FONT_STRETCH_NORMAL, 12.0f, L"en-us", fmtTiny_.GetAddressOf()), "TextFormat tiny");

    ThrowIfFailed(ctx_->CreateSolidColorBrush(D2D1::ColorF(0xF2F2F2, 1.0f), brushWhite_.GetAddressOf()), "Brush");
    ThrowIfFailed(ctx_->CreateSolidColorBrush(D2D1::ColorF(0x4FC3F7, 1.0f), brushAccent_.GetAddressOf()), "Brush accent");
    ThrowIfFailed(ctx_->CreateSolidColorBrush(D2D1::ColorF(0xAEB2BC, 1.0f), brushLabel_.GetAddressOf()), "Brush label");
    ThrowIfFailed(ctx_->CreateSolidColorBrush(D2D1::ColorF(0x0E1014, 0.72f), brushBg_.GetAddressOf()), "Brush bg");

    UNREFERENCED_PARAMETER(fmt);
    return true;
}

void Hud::EnsureBitmap(ID3D11Texture2D* backbuffer) {
    // D3D11 flip-model: GetBuffer(0) returns one texture object that always
    // aliases the current back buffer, so the D2D bitmap is created once.
    if (bitmap_ && bitmapFor_ == backbuffer) return;
    bitmap_.Reset();
    bitmapFor_ = nullptr;
    D3D11_TEXTURE2D_DESC d{};
    backbuffer->GetDesc(&d);
    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(d.Format, D2D1_ALPHA_MODE_IGNORE));
    CPtr<IDXGISurface> surf;
    if (FAILED(backbuffer->QueryInterface(IID_PPV_ARGS(surf.GetAddressOf())))) return;
    if (FAILED(ctx_->CreateBitmapFromDxgiSurface(surf.Get(), &bp, bitmap_.GetAddressOf()))) return;
    w_ = d.Width; h_ = d.Height;
    bitmapFor_ = backbuffer;
}

void Hud::Draw(ID3D11Texture2D* target, const HudState* s, const CursorDraw* cursor) {
    const bool drawCursor = cursor && cursor->visible && cursor->sprite && cursor->sprite->w;
    if (!s && !drawCursor) return;
    EnsureBitmap(target);
    if (!bitmap_) return;
    ctx_->SetTarget(bitmap_.Get());
    ctx_->BeginDraw();
    if (s) DrawStats(*s);
    if (drawCursor) {
        const CursorSprite& sp = *cursor->sprite;
        if (!cursorBmp_ || cursorBmpId_ != sp.id) {
            cursorBmp_.Reset();
            const D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
            if (SUCCEEDED(ctx_->CreateBitmap(D2D1_SIZE_U{ sp.w, sp.h }, sp.bgra.data(), sp.w * 4, bp,
                                             cursorBmp_.GetAddressOf())))
                cursorBmpId_ = sp.id;
        }
        if (cursorBmp_) {
            const D2D1_RECT_F r{ cursor->x, cursor->y, cursor->x + float(sp.w) * cursor->scale,
                                 cursor->y + float(sp.h) * cursor->scale };
            // Nearest keeps cursor pixel art crisp at integer-ish scales.
            ctx_->DrawBitmap(cursorBmp_.Get(), r, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
        }
    }
    ctx_->EndDraw();
    ctx_->SetTarget(nullptr);
}

void Hud::DrawStats(const HudState& s) {
    // Translucent pill: REAL fps (what the game renders) and GENERATED fps
    // side by side, then output / latency / pacing / GPU cost lines.
    const D2D1_ROUNDED_RECT pill = { { 8.f, 8.f, 372.f, 128.f }, 12.f, 12.f };
    ctx_->FillRoundedRectangle(pill, brushBg_.Get());

    const D2D1_RECT_F rBaseLbl = { 26.f, 18.f, 140.f, 34.f };
    const D2D1_RECT_F rBaseVal = { 26.f, 32.f, 150.f, 70.f };
    const D2D1_RECT_F rGenLbl  = { 170.f, 18.f, 360.f, 34.f };
    const D2D1_RECT_F rGenVal  = { 170.f, 32.f, 360.f, 70.f };
    const D2D1_RECT_F rSub1    = { 26.f, 74.f, 364.f, 94.f };
    const D2D1_RECT_F rSub2    = { 26.f, 96.f, 364.f, 116.f };

    ctx_->DrawTextW(L"REAL", 4, fmtTiny_.Get(), rBaseLbl, brushLabel_.Get());
    wchar_t num[48];
    swprintf_s(num, L"%.0f", double(s.srcFps));
    ctx_->DrawTextW(num, UINT32(wcslen(num)), fmtBig_.Get(), rBaseVal, brushWhite_.Get());

    ctx_->DrawTextW(L"GENERATED", 9, fmtTiny_.Get(), rGenLbl, brushLabel_.Get());
    if (s.genFps > 0.5f) {
        swprintf_s(num, L"+%.0f  %ls", double(s.genFps), s.fgLabel.c_str());
        ctx_->DrawTextW(num, UINT32(wcslen(num)), fmtBig_.Get(), rGenVal, brushAccent_.Get());
    } else {
        ctx_->DrawTextW(L"OFF", 3, fmtBig_.Get(), rGenVal, brushLabel_.Get());
    }

    wchar_t sub[192];
    if (s.scanoutP50 > 0.f)
        swprintf_s(sub, L"out %.0f fps @ %.2f Hz   capture\x2192screen %.1f ms (submit p50 %.1f)",
                   double(s.outFps), double(s.displayHz), double(s.scanoutP50), double(s.latencyP50));
    else
        swprintf_s(sub, L"out %.0f fps   latency p50 %.1f / p95 %.1f ms",
                   double(s.outFps), double(s.latencyP50), double(s.latencyP95));
    ctx_->DrawTextW(sub, UINT32(wcslen(sub)), fmtSmall_.Get(), rSub1, brushLabel_.Get());
    if (s.gpuUtil >= 0.f)
        swprintf_s(sub, L"frame %.2f \x00B1 %.2f ms   GPU %.0f%% (FlowScale %.0f%%, %.2f+%.2f ms)",
                   double(s.frameTimeMs), double(s.pacingJitterMs), double(s.gpuUtil), double(s.gpuUtilOurs),
                   double(s.gpuMs), double(s.gpuFlowMs));
    else
        swprintf_s(sub, L"frame %.2f \x00B1 %.2f ms   GPU %.2f ms/frame + %.2f ms flow",
                   double(s.frameTimeMs), double(s.pacingJitterMs), double(s.gpuMs), double(s.gpuFlowMs));
    ctx_->DrawTextW(sub, UINT32(wcslen(sub)), fmtSmall_.Get(), rSub2, brushLabel_.Get());
}

void Hud::Resize(uint32_t width, uint32_t height, ID3D11Texture2D* backbuffer) {
    w_ = width; h_ = height;
    EnsureBitmap(backbuffer);
}

void Hud::Shutdown() {
    cursorBmp_.Reset(); cursorBmpId_ = 0;
    bitmap_.Reset(); bitmapFor_ = nullptr; brushBg_.Reset(); ctx_.Reset(); d2dDev_.Reset(); factory_.Reset();
    fmtBig_.Reset(); fmtSmall_.Reset(); fmtTiny_.Reset(); dwrite_.Reset();
    brushWhite_.Reset(); brushAccent_.Reset(); brushLabel_.Reset();
}

} // namespace fs
