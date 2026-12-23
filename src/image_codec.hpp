#pragma once

#include <wincodec.h>
#include <wrl/client.h>
#include <cstdint>
#include <vector>

namespace wave {

class ImageCodec {
public:
    ImageCodec();
    ~ImageCodec();

    bool init();

    bool encodeJpeg(const uint8_t* bgra, uint16_t width, uint16_t height,
                    float quality, std::vector<uint8_t>& outJpeg);

    bool encodeJpegSubrect(const uint8_t* fullBgra, uint16_t fullWidth,
                           uint16_t rx, uint16_t ry, uint16_t rw, uint16_t rh,
                           float quality, std::vector<uint8_t>& outJpeg);

    bool decodeJpeg(const uint8_t* jpegData, size_t jpegSize,
                    uint16_t& outWidth, uint16_t& outHeight, std::vector<uint8_t>& outBgra);

private:
    Microsoft::WRL::ComPtr<IWICImagingFactory> factory_;
    std::vector<uint8_t> bgrScratch_;
};

} // namespace wave
