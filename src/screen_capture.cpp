#include "screen_capture.hpp"

#include <algorithm>
#include <cstring>

namespace wave {

namespace {
uint64_t fnv1a64Sampled(const uint8_t* data, size_t len) {
    uint64_t hash = 14695981039346656037ULL;
    for (size_t i = 0; i < len; i += 16) {
        hash ^= data[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}
} // namespace

ScreenCapture::ScreenCapture() = default;

ScreenCapture::~ScreenCapture() {
    releaseDxgi();
    releaseGdi();
    if (curDc_ && curOldBitmap_) SelectObject(curDc_, curOldBitmap_);
    if (curBitmap_) DeleteObject(curBitmap_);
    if (curDc_) DeleteDC(curDc_);
}

bool ScreenCapture::init(uint8_t monitorIndex) {
    monitorIndex_ = monitorIndex;
    if (initDxgi(monitorIndex_)) {
        useDxgi_ = true;
        return true;
    }
    releaseDxgi();
    if (initGdi()) {
        useDxgi_ = false;
        return true;
    }
    return false;
}

bool ScreenCapture::setMonitor(uint8_t monitorIndex) {
    if (monitorCount_ > 0) {
        monitorIndex = static_cast<uint8_t>(monitorIndex % monitorCount_);
    }
    releaseDxgi();
    releaseGdi();
    return init(monitorIndex);
}

bool ScreenCapture::initDxgi(uint8_t monitorIndex) {
    D3D_FEATURE_LEVEL featureLevel{};
    HRESULT hr = D3D11CreateDevice(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        0,
        nullptr,
        0,
        D3D11_SDK_VERSION,
        &d3dDevice_,
        &featureLevel,
        &d3dContext_
    );
    if (FAILED(hr)) return false;

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(d3dDevice_.As(&dxgiDevice))) return false;

    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgiDevice->GetAdapter(&adapter))) return false;

    // Count available outputs
    UINT count = 0;
    Microsoft::WRL::ComPtr<IDXGIOutput> tmpOut;
    while (adapter->EnumOutputs(count, &tmpOut) != DXGI_ERROR_NOT_FOUND) {
        tmpOut.Reset();
        ++count;
    }
    if (count == 0) return false;
    monitorCount_ = static_cast<uint8_t>(std::min<UINT>(count, 16));
    uint8_t targetIdx = static_cast<uint8_t>(monitorIndex % monitorCount_);

    Microsoft::WRL::ComPtr<IDXGIOutput> output;
    if (FAILED(adapter->EnumOutputs(targetIdx, &output))) return false;

    DXGI_OUTPUT_DESC outDesc{};
    if (SUCCEEDED(output->GetDesc(&outDesc))) {
        monitorRect_ = outDesc.DesktopCoordinates;
    }

    Microsoft::WRL::ComPtr<IDXGIOutput1> output1;
    if (FAILED(output.As(&output1))) return false;

    hr = output1->DuplicateOutput(d3dDevice_.Get(), &duplication_);
    if (FAILED(hr)) return false;

    DXGI_OUTDUPL_DESC desc{};
    duplication_->GetDesc(&desc);
    width_ = static_cast<uint16_t>(desc.ModeDesc.Width);
    height_ = static_cast<uint16_t>(desc.ModeDesc.Height);

    D3D11_TEXTURE2D_DESC texDesc{};
    texDesc.Width = width_;
    texDesc.Height = height_;
    texDesc.MipLevels = 1;
    texDesc.ArraySize = 1;
    texDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    texDesc.SampleDesc.Count = 1;
    texDesc.Usage = D3D11_USAGE_STAGING;
    texDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    hr = d3dDevice_->CreateTexture2D(&texDesc, nullptr, &stagingTex_);
    return SUCCEEDED(hr);
}

void ScreenCapture::releaseDxgi() {
    stagingTex_.Reset();
    duplication_.Reset();
    d3dContext_.Reset();
    d3dDevice_.Reset();
}

bool ScreenCapture::initGdi() {
    releaseGdi();
    monitorCount_ = 1;
    width_ = static_cast<uint16_t>(GetSystemMetrics(SM_CXSCREEN));
    height_ = static_cast<uint16_t>(GetSystemMetrics(SM_CYSCREEN));
    monitorRect_ = {0, 0, width_, height_};
    if (width_ == 0 || height_ == 0) return false;

    screenDc_ = GetDC(nullptr);
    if (!screenDc_) return false;

    memDc_ = CreateCompatibleDC(screenDc_);
    if (!memDc_) return false;

    memBitmap_ = CreateCompatibleBitmap(screenDc_, width_, height_);
    if (!memBitmap_) return false;

    oldBitmap_ = SelectObject(memDc_, memBitmap_);
    lastGdiHash_ = 0;
    return true;
}

void ScreenCapture::releaseGdi() {
    if (memDc_ && oldBitmap_) {
        SelectObject(memDc_, oldBitmap_);
        oldBitmap_ = nullptr;
    }
    if (memBitmap_) {
        DeleteObject(memBitmap_);
        memBitmap_ = nullptr;
    }
    if (memDc_) {
        DeleteDC(memDc_);
        memDc_ = nullptr;
    }
    if (screenDc_) {
        ReleaseDC(nullptr, screenDc_);
        screenDc_ = nullptr;
    }
}

void ScreenCapture::drawCursorOnBgra(CapturedFrame& frame) {
    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    if (!GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING)) return;

    ICONINFO ii{};
    if (!GetIconInfo(ci.hCursor, &ii)) return;

    const int cx = ci.ptScreenPos.x - monitorRect_.left - static_cast<int>(ii.xHotspot);
    const int cy = ci.ptScreenPos.y - monitorRect_.top - static_cast<int>(ii.yHotspot);

    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    if (ii.hbmColor) DeleteObject(ii.hbmColor);

    if (cx >= frame.width || cy >= frame.height || cx + 32 <= 0 || cy + 32 <= 0) {
        return;
    }

    constexpr int kCurSize = 32;
    if (!curDc_) {
        HDC hdcScreen = GetDC(nullptr);
        curDc_ = CreateCompatibleDC(hdcScreen);
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = kCurSize;
        bmi.bmiHeader.biHeight = -kCurSize;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        curBitmap_ = CreateDIBSection(curDc_, &bmi, DIB_RGB_COLORS, reinterpret_cast<void**>(&curPixels_), nullptr, 0);
        if (curBitmap_) {
            curOldBitmap_ = SelectObject(curDc_, curBitmap_);
        }
        ReleaseDC(nullptr, hdcScreen);
    }

    if (curDc_ && curBitmap_ && curPixels_) {
        for (int y = 0; y < kCurSize; ++y) {
            int fy = cy + y;
            if (fy < 0 || fy >= frame.height) continue;
            for (int x = 0; x < kCurSize; ++x) {
                int fx = cx + x;
                if (fx < 0 || fx >= frame.width) continue;
                const size_t idx = (static_cast<size_t>(fy) * frame.width + fx) * 4;
                curPixels_[y * kCurSize + x] =
                    (static_cast<uint32_t>(frame.bgra[idx + 0])) |
                    (static_cast<uint32_t>(frame.bgra[idx + 1]) << 8) |
                    (static_cast<uint32_t>(frame.bgra[idx + 2]) << 16) |
                    (0xFF000000U);
            }
        }

        DrawIconEx(curDc_, 0, 0, ci.hCursor, kCurSize, kCurSize, 0, nullptr, DI_NORMAL);
        GdiFlush();

        for (int y = 0; y < kCurSize; ++y) {
            int fy = cy + y;
            if (fy < 0 || fy >= frame.height) continue;
            for (int x = 0; x < kCurSize; ++x) {
                int fx = cx + x;
                if (fx < 0 || fx >= frame.width) continue;
                const uint32_t p = curPixels_[y * kCurSize + x];
                const size_t idx = (static_cast<size_t>(fy) * frame.width + fx) * 4;
                frame.bgra[idx + 0] = static_cast<uint8_t>(p & 0xFF);
                frame.bgra[idx + 1] = static_cast<uint8_t>((p >> 8) & 0xFF);
                frame.bgra[idx + 2] = static_cast<uint8_t>((p >> 16) & 0xFF);
                frame.bgra[idx + 3] = 255;
            }
        }
    }
}

CaptureStatus ScreenCapture::capture(CapturedFrame& outFrame, uint32_t timeoutMs) {
    if (useDxgi_) {
        CaptureStatus st = captureDxgi(outFrame, timeoutMs);
        if (st == CaptureStatus::Error) {
            releaseDxgi();
            if (initDxgi(monitorIndex_)) {
                return captureDxgi(outFrame, timeoutMs);
            }
            releaseDxgi();
            if (initGdi()) {
                useDxgi_ = false;
                return captureGdi(outFrame);
            }
        }
        return st;
    }
    return captureGdi(outFrame);
}

CaptureStatus ScreenCapture::captureDxgi(CapturedFrame& outFrame, uint32_t timeoutMs) {
    if (!duplication_) return CaptureStatus::Error;

    DXGI_OUTDUPL_FRAME_INFO frameInfo{};
    Microsoft::WRL::ComPtr<IDXGIResource> desktopRes;
    HRESULT hr = duplication_->AcquireNextFrame(timeoutMs, &frameInfo, &desktopRes);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
        return CaptureStatus::Unchanged;
    }
    if (FAILED(hr)) {
        return CaptureStatus::Error;
    }

    // DXGI returns LastPresentTime == 0 for cursor-only/metadata updates where the
    // acquired texture may be uninitialized/black; skip to avoid black flashes.
    if (frameInfo.LastPresentTime.QuadPart == 0) {
        duplication_->ReleaseFrame();
        return CaptureStatus::Unchanged;
    }

    Microsoft::WRL::ComPtr<ID3D11Texture2D> acquiredTex;
    hr = desktopRes.As(&acquiredTex);
    if (FAILED(hr)) {
        duplication_->ReleaseFrame();
        return CaptureStatus::Error;
    }

    d3dContext_->CopyResource(stagingTex_.Get(), acquiredTex.Get());
    duplication_->ReleaseFrame();

    D3D11_MAPPED_SUBRESOURCE mapped{};
    hr = d3dContext_->Map(stagingTex_.Get(), 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr)) {
        return CaptureStatus::Error;
    }

    outFrame.width = width_;
    outFrame.height = height_;
    const size_t rowBytes = static_cast<size_t>(width_) * 4;
    outFrame.bgra.resize(rowBytes * height_);

    const auto* src = static_cast<const uint8_t*>(mapped.pData);
    for (uint16_t y = 0; y < height_; ++y) {
        std::memcpy(outFrame.bgra.data() + static_cast<size_t>(y) * rowBytes,
                    src + static_cast<size_t>(y) * mapped.RowPitch,
                    rowBytes);
    }

    d3dContext_->Unmap(stagingTex_.Get(), 0);
    drawCursorOnBgra(outFrame);
    return CaptureStatus::Ok;
}

CaptureStatus ScreenCapture::captureGdi(CapturedFrame& outFrame) {
    if (!screenDc_ || !memDc_ || !memBitmap_) return CaptureStatus::Error;

    if (!BitBlt(memDc_, 0, 0, width_, height_, screenDc_, 0, 0, SRCCOPY)) {
        return CaptureStatus::Error;
    }

    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    if (GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING)) {
        ICONINFO ii{};
        if (GetIconInfo(ci.hCursor, &ii)) {
            DrawIconEx(memDc_,
                       ci.ptScreenPos.x - static_cast<int>(ii.xHotspot),
                       ci.ptScreenPos.y - static_cast<int>(ii.yHotspot),
                       ci.hCursor, 0, 0, 0, nullptr, DI_NORMAL);
            if (ii.hbmMask) DeleteObject(ii.hbmMask);
            if (ii.hbmColor) DeleteObject(ii.hbmColor);
        }
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width_;
    bmi.bmiHeader.biHeight = -static_cast<LONG>(height_);
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    outFrame.width = width_;
    outFrame.height = height_;
    outFrame.bgra.resize(static_cast<size_t>(width_) * height_ * 4);

    if (GetDIBits(memDc_, memBitmap_, 0, height_, outFrame.bgra.data(), &bmi, DIB_RGB_COLORS) == 0) {
        return CaptureStatus::Error;
    }

    uint64_t hash = fnv1a64Sampled(outFrame.bgra.data(), outFrame.bgra.size());
    if (hash == lastGdiHash_) {
        return CaptureStatus::Unchanged;
    }
    lastGdiHash_ = hash;
    return CaptureStatus::Ok;
}

} // namespace wave
