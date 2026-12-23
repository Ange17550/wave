#include "h264_codec.hpp"

#include <codecapi.h>
#include <dxgi.h>
#include <mferror.h>
#include <wmcodecdsp.h>
#include <algorithm>
#include <cstring>

namespace wave {

namespace {
struct GpuAdapterInfo {
    std::wstring name;
    UINT vendorId = 0;
};

std::vector<GpuAdapterInfo> enumerateDxgiGpus() {
    std::vector<GpuAdapterInfo> gpus;
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        return gpus;
    }
    for (UINT i = 0; ; ++i) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc))) {
            if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
            gpus.push_back({desc.Description, desc.VendorId});
        }
    }
    return gpus;
}

bool mftMatchesVendor(IMFActivate* act, UINT vendorId) {
    if (!act || vendorId == 0) return false;
    wchar_t* friendly = nullptr;
    UINT32 len = 0;
    bool match = false;
    if (SUCCEEDED(act->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &friendly, &len)) && friendly) {
        std::wstring s(friendly);
        for (auto& ch : s) ch = static_cast<wchar_t>(towlower(ch));
        if (vendorId == 0x10DE && s.find(L"nvidia") != std::wstring::npos) match = true;
        else if (vendorId == 0x8086 && s.find(L"intel") != std::wstring::npos) match = true;
        else if (vendorId == 0x1002 && (s.find(L"amd") != std::wstring::npos || s.find(L"radeon") != std::wstring::npos)) match = true;
        CoTaskMemFree(friendly);
    }
    return match;
}

uint8_t clampU8(int v) {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

void bgraToNv12(const uint8_t* __restrict bgra, uint16_t w, uint16_t h, std::vector<uint8_t>& nv12) {
    const size_t yPlaneSize = static_cast<size_t>(w) * h;
    nv12.resize(yPlaneSize + yPlaneSize / 2);
    uint8_t* __restrict yPlane = nv12.data();
    uint8_t* __restrict uvPlane = nv12.data() + yPlaneSize;

    // Single-pass 2x2 block conversion: cuts memory bandwidth in half
    for (uint16_t y = 0; y + 1 < h; y += 2) {
        const uint8_t* __restrict row0 = bgra + static_cast<size_t>(y) * w * 4;
        const uint8_t* __restrict row1 = row0 + static_cast<size_t>(w) * 4;
        uint8_t* __restrict yRow0 = yPlane + static_cast<size_t>(y) * w;
        uint8_t* __restrict yRow1 = yRow0 + w;
        uint8_t* __restrict uvRow = uvPlane + static_cast<size_t>(y >> 1) * w;

        for (uint16_t x = 0; x + 1 < w; x += 2) {
            const size_t p00 = static_cast<size_t>(x) * 4;
            const size_t p01 = p00 + 4;

            int b00 = row0[p00 + 0], g00 = row0[p00 + 1], r00 = row0[p00 + 2];
            int b01 = row0[p01 + 0], g01 = row0[p01 + 1], r01 = row0[p01 + 2];
            int b10 = row1[p00 + 0], g10 = row1[p00 + 1], r10 = row1[p00 + 2];
            int b11 = row1[p01 + 0], g11 = row1[p01 + 1], r11 = row1[p01 + 2];

            yRow0[x]     = clampU8(((66 * r00 + 129 * g00 + 25 * b00 + 128) >> 8) + 16);
            yRow0[x + 1] = clampU8(((66 * r01 + 129 * g01 + 25 * b01 + 128) >> 8) + 16);
            yRow1[x]     = clampU8(((66 * r10 + 129 * g10 + 25 * b10 + 128) >> 8) + 16);
            yRow1[x + 1] = clampU8(((66 * r11 + 129 * g11 + 25 * b11 + 128) >> 8) + 16);

            int b = (b00 + b01 + b10 + b11) >> 2;
            int g = (g00 + g01 + g10 + g11) >> 2;
            int r = (r00 + r01 + r10 + r11) >> 2;
            uvRow[x]     = clampU8(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
            uvRow[x + 1] = clampU8(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
        }
    }
}

void nv12ToBgra(const uint8_t* __restrict nv12, uint16_t w, uint16_t h, UINT32 stride, std::vector<uint8_t>& bgra) {
    const uint8_t* __restrict yPlane = nv12;
    const uint8_t* __restrict uvPlane = nv12 + static_cast<size_t>(stride) * h;
    bgra.resize(static_cast<size_t>(w) * h * 4);
    uint8_t* __restrict dstBase = bgra.data();

    for (uint16_t y = 0; y < h; ++y) {
        const uint8_t* __restrict yRow = yPlane + static_cast<size_t>(y) * stride;
        const uint8_t* __restrict uvRow = uvPlane + static_cast<size_t>(y >> 1) * stride;
        uint8_t* __restrict dst = dstBase + static_cast<size_t>(y) * w * 4;
        for (uint16_t x = 0; x + 1 < w; x += 2) {
            int d = static_cast<int>(uvRow[x]) - 128;
            int e = static_cast<int>(uvRow[x + 1]) - 128;
            int rOff = 409 * e + 128;
            int gOff = -100 * d - 208 * e + 128;
            int bOff = 516 * d + 128;

            int c0 = 298 * (static_cast<int>(yRow[x]) - 16);
            int c1 = 298 * (static_cast<int>(yRow[x + 1]) - 16);

            const size_t o0 = static_cast<size_t>(x) * 4;
            dst[o0 + 0] = clampU8((c0 + bOff) >> 8);
            dst[o0 + 1] = clampU8((c0 + gOff) >> 8);
            dst[o0 + 2] = clampU8((c0 + rOff) >> 8);
            dst[o0 + 3] = 255;

            dst[o0 + 4] = clampU8((c1 + bOff) >> 8);
            dst[o0 + 5] = clampU8((c1 + gOff) >> 8);
            dst[o0 + 6] = clampU8((c1 + rOff) >> 8);
            dst[o0 + 7] = 255;
        }
    }
}
} // namespace

std::vector<std::wstring> enumerateH264Encoders() {
    std::vector<std::wstring> names;
    names.push_back(L"Auto");

    auto gpus = enumerateDxgiGpus();
    for (const auto& g : gpus) {
        names.push_back(g.name);
    }
    return names;
}

H264Encoder::H264Encoder() = default;
H264Encoder::~H264Encoder() { shutdown(); }

bool H264Encoder::init(uint16_t width, uint16_t height, uint32_t bitrateBps,
                       uint32_t fps, int preferredEncoderIndex) {
    shutdown();
    // H.264 NV12 requires even dimensions
    width_ = static_cast<uint16_t>(width & ~1U);
    height_ = static_cast<uint16_t>(height & ~1U);
    if (width_ == 0 || height_ == 0) return false;

    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) return false;
    mfStarted_ = true;

    UINT targetVendor = 0;
    if (preferredEncoderIndex > 0) {
        auto gpus = enumerateDxgiGpus();
        if (static_cast<size_t>(preferredEncoderIndex - 1) < gpus.size()) {
            targetVendor = gpus[static_cast<size_t>(preferredEncoderIndex - 1)].vendorId;
        }
    }

    MFT_REGISTER_TYPE_INFO inInfo{MFMediaType_Video, MFVideoFormat_NV12};
    MFT_REGISTER_TYPE_INFO outInfo{MFMediaType_Video, MFVideoFormat_H264};
    IMFActivate** activates = nullptr;
    UINT32 count = 0;

    // Try synchronous hardware/local MFTs first, matching the chosen GPU vendor if specified
    HRESULT hr = MFTEnumEx(
        MFT_CATEGORY_VIDEO_ENCODER,
        MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
        &inInfo, &outInfo, &activates, &count
    );
    UINT32 chosenIdx = 0;
    if (SUCCEEDED(hr) && count > 0 && targetVendor != 0) {
        for (UINT32 i = 0; i < count; ++i) {
            if (mftMatchesVendor(activates[i], targetVendor)) {
                chosenIdx = i;
                break;
            }
        }
    }
    if (FAILED(hr) || count == 0) {
        if (activates) CoTaskMemFree(activates);
        shutdown();
        return false;
    }

    hr = activates[chosenIdx]->ActivateObject(IID_PPV_ARGS(&mft_));
    for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
    CoTaskMemFree(activates);
    if (FAILED(hr) || !mft_) {
        shutdown();
        return false;
    }

    Microsoft::WRL::ComPtr<ICodecAPI> codecApi;
    if (SUCCEEDED(mft_.As(&codecApi))) {
        VARIANT v{};
        VariantInit(&v);
        v.vt = VT_BOOL;
        v.boolVal = VARIANT_TRUE;
        codecApi->SetValue(&CODECAPI_AVLowLatencyMode, &v);

        VARIANT bframes{};
        VariantInit(&bframes);
        bframes.vt = VT_UI4;
        bframes.ulVal = 0; // Zero B-frames = zero reordering latency
        codecApi->SetValue(&CODECAPI_AVEncMPVDefaultBPictureCount, &bframes);

        VARIANT speed{};
        VariantInit(&speed);
        speed.vt = VT_UI4;
        speed.ulVal = 0; // 0 = Maximum speed / lowest latency
        codecApi->SetValue(&CODECAPI_AVEncCommonQualityVsSpeed, &speed);
    }

    Microsoft::WRL::ComPtr<IMFMediaType> outType;
    MFCreateMediaType(&outType);
    outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    outType->SetUINT32(MF_MT_AVG_BITRATE, bitrateBps);
    outType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    outType->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Main);
    MFSetAttributeSize(outType.Get(), MF_MT_FRAME_SIZE, width_, height_);
    MFSetAttributeRatio(outType.Get(), MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(outType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

    if (FAILED(mft_->SetOutputType(0, outType.Get(), 0))) {
        shutdown();
        return false;
    }

    Microsoft::WRL::ComPtr<IMFMediaType> inType;
    MFCreateMediaType(&inType);
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, width_, height_);
    MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(inType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

    if (FAILED(mft_->SetInputType(0, inType.Get(), 0))) {
        shutdown();
        return false;
    }

    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    ready_ = true;
    return true;
}

void H264Encoder::shutdown() {
    if (mft_) {
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        mft_.Reset();
    }
    if (mfStarted_) {
        MFShutdown();
        mfStarted_ = false;
    }
    ready_ = false;
}

bool H264Encoder::encode(const uint8_t* bgra, uint16_t width, uint16_t height,
                         uint64_t timestamp100ns, std::vector<uint8_t>& outAnnexB) {
    outAnnexB.clear();
    if (!ready_ || !mft_ || !bgra) return false;
    if ((width & ~1U) != width_ || (height & ~1U) != height_) return false;

    bgraToNv12(bgra, width_, height_, nv12_);

    Microsoft::WRL::ComPtr<IMFMediaBuffer> inBuf;
    if (FAILED(MFCreateMemoryBuffer(static_cast<DWORD>(nv12_.size()), &inBuf))) return false;
    BYTE* dst = nullptr;
    if (FAILED(inBuf->Lock(&dst, nullptr, nullptr))) return false;
    std::memcpy(dst, nv12_.data(), nv12_.size());
    inBuf->Unlock();
    inBuf->SetCurrentLength(static_cast<DWORD>(nv12_.size()));

    Microsoft::WRL::ComPtr<IMFSample> inSample;
    if (FAILED(MFCreateSample(&inSample))) return false;
    inSample->AddBuffer(inBuf.Get());
    inSample->SetSampleTime(static_cast<LONGLONG>(timestamp100ns));
    inSample->SetSampleDuration(166666);

    if (FAILED(mft_->ProcessInput(0, inSample.Get(), 0))) return false;

    MFT_OUTPUT_STREAM_INFO streamInfo{};
    mft_->GetOutputStreamInfo(0, &streamInfo);

    while (true) {
        MFT_OUTPUT_DATA_BUFFER outData{};
        Microsoft::WRL::ComPtr<IMFSample> outSample;
        if (!(streamInfo.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES)) {
            MFCreateSample(&outSample);
            Microsoft::WRL::ComPtr<IMFMediaBuffer> outBuf;
            MFCreateMemoryBuffer(std::max<DWORD>(streamInfo.cbSize, 256 * 1024), &outBuf);
            outSample->AddBuffer(outBuf.Get());
            outData.pSample = outSample.Get();
        }

        DWORD status = 0;
        HRESULT hr = mft_->ProcessOutput(0, 1, &outData, &status);
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
            break;
        }
        if (FAILED(hr)) {
            break;
        }

        if (outData.pSample) {
            Microsoft::WRL::ComPtr<IMFMediaBuffer> buf;
            if (SUCCEEDED(outData.pSample->ConvertToContiguousBuffer(&buf))) {
                BYTE* p = nullptr;
                DWORD len = 0;
                if (SUCCEEDED(buf->Lock(&p, nullptr, &len)) && p && len > 0) {
                    size_t old = outAnnexB.size();
                    outAnnexB.resize(old + len);
                    std::memcpy(outAnnexB.data() + old, p, len);
                    buf->Unlock();
                }
            }
            if (streamInfo.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) {
                outData.pSample->Release();
            }
        }
    }

    return !outAnnexB.empty();
}

H264Decoder::H264Decoder() = default;
H264Decoder::~H264Decoder() { shutdown(); }

bool H264Decoder::init(uint16_t width, uint16_t height) {
    shutdown();
    width_ = static_cast<uint16_t>(width & ~1U);
    height_ = static_cast<uint16_t>(height & ~1U);
    if (width_ == 0 || height_ == 0) return false;

    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) return false;
    mfStarted_ = true;

    MFT_REGISTER_TYPE_INFO inInfo{MFMediaType_Video, MFVideoFormat_H264};
    MFT_REGISTER_TYPE_INFO outInfo{MFMediaType_Video, MFVideoFormat_NV12};
    IMFActivate** activates = nullptr;
    UINT32 count = 0;

    HRESULT hr = MFTEnumEx(
        MFT_CATEGORY_VIDEO_DECODER,
        MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER,
        &inInfo, &outInfo, &activates, &count
    );
    if (FAILED(hr) || count == 0) {
        if (activates) CoTaskMemFree(activates);
        shutdown();
        return false;
    }

    hr = activates[0]->ActivateObject(IID_PPV_ARGS(&mft_));
    for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
    CoTaskMemFree(activates);
    if (FAILED(hr) || !mft_) {
        shutdown();
        return false;
    }

    Microsoft::WRL::ComPtr<IMFMediaType> inType;
    MFCreateMediaType(&inType);
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, width_, height_);
    if (FAILED(mft_->SetInputType(0, inType.Get(), 0))) {
        shutdown();
        return false;
    }

    // Pick NV12 output type
    bool outSet = false;
    for (DWORD idx = 0; ; ++idx) {
        Microsoft::WRL::ComPtr<IMFMediaType> avail;
        if (FAILED(mft_->GetOutputAvailableType(0, idx, &avail))) break;
        GUID sub{};
        if (SUCCEEDED(avail->GetGUID(MF_MT_SUBTYPE, &sub)) && sub == MFVideoFormat_NV12) {
            if (SUCCEEDED(mft_->SetOutputType(0, avail.Get(), 0))) {
                outSet = true;
                break;
            }
        }
    }
    if (!outSet) {
        shutdown();
        return false;
    }

    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    ready_ = true;
    return true;
}

void H264Decoder::shutdown() {
    if (mft_) {
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        mft_.Reset();
    }
    if (mfStarted_) {
        MFShutdown();
        mfStarted_ = false;
    }
    ready_ = false;
}

bool H264Decoder::decode(const uint8_t* annexB, size_t size,
                         uint16_t& outWidth, uint16_t& outHeight, std::vector<uint8_t>& outBgra) {
    if (!ready_ || !mft_ || !annexB || size == 0) return false;

    Microsoft::WRL::ComPtr<IMFMediaBuffer> inBuf;
    if (FAILED(MFCreateMemoryBuffer(static_cast<DWORD>(size), &inBuf))) return false;
    BYTE* dst = nullptr;
    if (FAILED(inBuf->Lock(&dst, nullptr, nullptr))) return false;
    std::memcpy(dst, annexB, size);
    inBuf->Unlock();
    inBuf->SetCurrentLength(static_cast<DWORD>(size));

    Microsoft::WRL::ComPtr<IMFSample> inSample;
    if (FAILED(MFCreateSample(&inSample))) return false;
    inSample->AddBuffer(inBuf.Get());

    if (FAILED(mft_->ProcessInput(0, inSample.Get(), 0))) return false;

    bool gotFrame = false;
    while (true) {
        MFT_OUTPUT_STREAM_INFO streamInfo{};
        mft_->GetOutputStreamInfo(0, &streamInfo);

        MFT_OUTPUT_DATA_BUFFER outData{};
        Microsoft::WRL::ComPtr<IMFSample> outSample;
        if (!(streamInfo.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES)) {
            MFCreateSample(&outSample);
            Microsoft::WRL::ComPtr<IMFMediaBuffer> outBuf;
            MFCreateMemoryBuffer(std::max<DWORD>(streamInfo.cbSize, static_cast<DWORD>(width_) * height_ * 2), &outBuf);
            outSample->AddBuffer(outBuf.Get());
            outData.pSample = outSample.Get();
        }

        DWORD status = 0;
        HRESULT hr = mft_->ProcessOutput(0, 1, &outData, &status);
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            for (DWORD idx = 0; ; ++idx) {
                Microsoft::WRL::ComPtr<IMFMediaType> avail;
                if (FAILED(mft_->GetOutputAvailableType(0, idx, &avail))) break;
                GUID sub{};
                if (SUCCEEDED(avail->GetGUID(MF_MT_SUBTYPE, &sub)) && sub == MFVideoFormat_NV12) {
                    if (SUCCEEDED(mft_->SetOutputType(0, avail.Get(), 0))) {
                        UINT32 nw = 0, nh = 0;
                        MFGetAttributeSize(avail.Get(), MF_MT_FRAME_SIZE, &nw, &nh);
                        if (nw > 0 && nh > 0) {
                            width_ = static_cast<uint16_t>(nw);
                            height_ = static_cast<uint16_t>(nh);
                        }
                        break;
                    }
                }
            }
            continue;
        }
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT || FAILED(hr)) {
            break;
        }

        if (outData.pSample) {
            Microsoft::WRL::ComPtr<IMFMediaBuffer> buf;
            if (SUCCEEDED(outData.pSample->ConvertToContiguousBuffer(&buf))) {
                BYTE* p = nullptr;
                DWORD len = 0;
                if (SUCCEEDED(buf->Lock(&p, nullptr, &len)) && p && len >= static_cast<DWORD>(width_) * height_ * 3 / 2) {
                    outWidth = width_;
                    outHeight = height_;
                    nv12ToBgra(p, width_, height_, width_, outBgra);
                    gotFrame = true;
                    buf->Unlock();
                }
            }
            if (streamInfo.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) {
                outData.pSample->Release();
            }
        }
    }

    return gotFrame;
}

} // namespace wave
