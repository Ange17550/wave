#include "image_codec.hpp"

#include <objbase.h>
#include <shlwapi.h>

namespace wave {

ImageCodec::ImageCodec() = default;
ImageCodec::~ImageCodec() = default;

bool ImageCodec::init() {
    HRESULT hr = CoCreateInstance(
        CLSID_WICImagingFactory,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&factory_)
    );
    return SUCCEEDED(hr);
}

bool ImageCodec::encodeJpeg(const uint8_t* bgra, uint16_t width, uint16_t height,
                            float quality, std::vector<uint8_t>& outJpeg) {
    return encodeJpegSubrect(bgra, width, 0, 0, width, height, quality, outJpeg);
}

bool ImageCodec::encodeJpegSubrect(const uint8_t* fullBgra, uint16_t fullWidth,
                                   uint16_t rx, uint16_t ry, uint16_t rw, uint16_t rh,
                                   float quality, std::vector<uint8_t>& outJpeg) {
    if (!factory_ || !fullBgra || rw == 0 || rh == 0) return false;

    Microsoft::WRL::ComPtr<IStream> stream;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) return false;

    Microsoft::WRL::ComPtr<IWICBitmapEncoder> encoder;
    if (FAILED(factory_->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder))) return false;
    if (FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) return false;

    Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> frame;
    Microsoft::WRL::ComPtr<IPropertyBag2> props;
    if (FAILED(encoder->CreateNewFrame(&frame, &props))) return false;

    PROPBAG2 opt{};
    opt.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
    VARIANT var{};
    VariantInit(&var);
    var.vt = VT_R4;
    var.fltVal = quality;
    props->Write(1, &opt, &var);

    if (FAILED(frame->Initialize(props.Get()))) return false;
    if (FAILED(frame->SetSize(rw, rh))) return false;

    // JPEG does not support alpha; WIC expects 24bppBGR (3 bytes/pixel).
    WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
    if (FAILED(frame->SetPixelFormat(&fmt))) return false;

    bgrScratch_.resize(static_cast<size_t>(rw) * rh * 3);
    uint8_t* __restrict dstBase = bgrScratch_.data();
    for (uint16_t y = 0; y < rh; ++y) {
        const uint8_t* __restrict srcRow = fullBgra + (static_cast<size_t>(ry + y) * fullWidth + rx) * 4;
        uint8_t* __restrict dstRow = dstBase + static_cast<size_t>(y) * rw * 3;
        for (uint16_t x = 0; x < rw; ++x) {
            dstRow[x * 3 + 0] = srcRow[x * 4 + 0];
            dstRow[x * 3 + 1] = srcRow[x * 4 + 1];
            dstRow[x * 3 + 2] = srcRow[x * 4 + 2];
        }
    }

    const UINT stride = static_cast<UINT>(rw) * 3;
    const UINT bufSize = stride * static_cast<UINT>(rh);
    if (FAILED(frame->WritePixels(rh, stride, bufSize, dstBase))) {
        return false;
    }

    if (FAILED(frame->Commit())) return false;
    if (FAILED(encoder->Commit())) return false;

    STATSTG stat{};
    if (FAILED(stream->Stat(&stat, STATFLAG_NONAME))) return false;

    const size_t size = static_cast<size_t>(stat.cbSize.QuadPart);
    outJpeg.resize(size);

    LARGE_INTEGER zero{};
    if (FAILED(stream->Seek(zero, STREAM_SEEK_SET, nullptr))) return false;

    ULONG bytesRead = 0;
    if (FAILED(stream->Read(outJpeg.data(), static_cast<ULONG>(size), &bytesRead))) return false;
    outJpeg.resize(bytesRead);
    return true;
}

bool ImageCodec::decodeJpeg(const uint8_t* jpegData, size_t jpegSize,
                            uint16_t& outWidth, uint16_t& outHeight, std::vector<uint8_t>& outBgra) {
    if (!factory_ || !jpegData || jpegSize == 0) return false;

    Microsoft::WRL::ComPtr<IWICStream> wicStream;
    if (FAILED(factory_->CreateStream(&wicStream))) return false;
    if (FAILED(wicStream->InitializeFromMemory(const_cast<BYTE*>(jpegData), static_cast<DWORD>(jpegSize)))) {
        return false;
    }

    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory_->CreateDecoderFromStream(wicStream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder))) {
        return false;
    }

    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) return false;

    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h))) return false;
    outWidth = static_cast<uint16_t>(w);
    outHeight = static_cast<uint16_t>(h);

    Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory_->CreateFormatConverter(&converter))) return false;
    if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA,
                                     WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return false;
    }

    const UINT stride = w * 4;
    outBgra.resize(static_cast<size_t>(stride) * h);
    if (FAILED(converter->CopyPixels(nullptr, stride, static_cast<UINT>(outBgra.size()), outBgra.data()))) {
        return false;
    }
    return true;
}

} // namespace wave
