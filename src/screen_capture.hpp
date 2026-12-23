#pragma once

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <cstdint>
#include <vector>

namespace wave {

enum class CaptureStatus {
    Ok,
    Unchanged,
    Error
};

struct CapturedFrame {
    uint16_t width = 0;
    uint16_t height = 0;
    std::vector<uint8_t> bgra; // width * height * 4
};

class ScreenCapture {
public:
    ScreenCapture();
    ~ScreenCapture();

    ScreenCapture(const ScreenCapture&) = delete;
    ScreenCapture& operator=(const ScreenCapture&) = delete;

    bool init(uint8_t monitorIndex = 0);
    bool setMonitor(uint8_t monitorIndex);
    CaptureStatus capture(CapturedFrame& outFrame, uint32_t timeoutMs = 16);

    uint16_t width() const { return width_; }
    uint16_t height() const { return height_; }
    uint8_t monitorCount() const { return monitorCount_; }
    RECT monitorRect() const { return monitorRect_; }

private:
    bool initDxgi(uint8_t monitorIndex);
    void releaseDxgi();
    CaptureStatus captureDxgi(CapturedFrame& outFrame, uint32_t timeoutMs);

    bool initGdi();
    void releaseGdi();
    CaptureStatus captureGdi(CapturedFrame& outFrame);

    void drawCursorOnBgra(CapturedFrame& frame);

    bool useDxgi_ = false;
    uint8_t monitorIndex_ = 0;
    uint8_t monitorCount_ = 1;
    uint16_t width_ = 0;
    uint16_t height_ = 0;
    RECT monitorRect_{0, 0, 1920, 1080};

    // DXGI resources
    Microsoft::WRL::ComPtr<ID3D11Device> d3dDevice_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> d3dContext_;
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> duplication_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> stagingTex_;

    // GDI fallback resources
    HDC screenDc_ = nullptr;
    HDC memDc_ = nullptr;
    HBITMAP memBitmap_ = nullptr;
    HGDIOBJ oldBitmap_ = nullptr;
    uint64_t lastGdiHash_ = 0;

    // Last known cursor position for change detection
    POINT lastCursorPos_{-1, -1};

    // Cached 32x32 cursor DIBSection (avoids GDI alloc/free every frame)
    HDC curDc_ = nullptr;
    HBITMAP curBitmap_ = nullptr;
    HGDIOBJ curOldBitmap_ = nullptr;
    uint32_t* curPixels_ = nullptr;
};

} // namespace wave
