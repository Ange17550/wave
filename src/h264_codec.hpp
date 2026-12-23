#pragma once

#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>
#include <cstdint>
#include <string>
#include <vector>

namespace wave {

// Returns friendly names of available H.264 encoders:
// index 0 = "Auto (GPU rapide)", index 1..N = specific hardware GPU encoders.
std::vector<std::wstring> enumerateH264Encoders();

class H264Encoder {
public:
    H264Encoder();
    ~H264Encoder();

    bool init(uint16_t width, uint16_t height, uint32_t bitrateBps = 8000000,
              uint32_t fps = 60, int preferredEncoderIndex = 0);
    void shutdown();

    bool encode(const uint8_t* bgra, uint16_t width, uint16_t height,
                uint64_t timestamp100ns, std::vector<uint8_t>& outAnnexB);

    bool isReady() const { return ready_; }

private:
    Microsoft::WRL::ComPtr<IMFTransform> mft_;
    uint16_t width_ = 0;
    uint16_t height_ = 0;
    std::vector<uint8_t> nv12_;
    bool ready_ = false;
    bool mfStarted_ = false;
};

class H264Decoder {
public:
    H264Decoder();
    ~H264Decoder();

    bool init(uint16_t width, uint16_t height);
    void shutdown();

    bool decode(const uint8_t* annexB, size_t size,
                uint16_t& outWidth, uint16_t& outHeight, std::vector<uint8_t>& outBgra);

    bool isReady() const { return ready_; }

private:
    Microsoft::WRL::ComPtr<IMFTransform> mft_;
    uint16_t width_ = 0;
    uint16_t height_ = 0;
    bool ready_ = false;
    bool mfStarted_ = false;
};

} // namespace wave
