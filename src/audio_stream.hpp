#pragma once

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <cstdint>
#include <vector>

namespace wave {

constexpr uint32_t kAudioSampleRate = 48000;
constexpr uint16_t kAudioChannels = 2;
constexpr uint16_t kAudioBitsPerSample = 16;

class AudioCapture {
public:
    AudioCapture();
    ~AudioCapture();

    AudioCapture(const AudioCapture&) = delete;
    AudioCapture& operator=(const AudioCapture&) = delete;

    bool init(bool loopback = true);
    void stop();

    // Reads available non-silent PCM 16-bit stereo frames at sampleRate().
    bool readPcm(std::vector<uint8_t>& outPcm);
    uint32_t sampleRate() const { return srcRate_; }

private:
    Microsoft::WRL::ComPtr<IAudioClient> audioClient_;
    Microsoft::WRL::ComPtr<IAudioCaptureClient> captureClient_;
    uint32_t srcRate_ = 48000;
    uint16_t srcChannels_ = 2;
    uint16_t srcBits_ = 32;
    bool srcIsFloat_ = true;
    bool started_ = false;
};

class AudioPlayer {
public:
    AudioPlayer();
    ~AudioPlayer();

    AudioPlayer(const AudioPlayer&) = delete;
    AudioPlayer& operator=(const AudioPlayer&) = delete;

    bool init(uint32_t sampleRate = kAudioSampleRate);
    void stop();

    // Queues PCM 16-bit stereo data to the default playback device.
    void writePcm(const uint8_t* data, size_t sizeBytes);
    uint32_t sampleRate() const { return sampleRate_; }

private:
    Microsoft::WRL::ComPtr<IAudioClient> audioClient_;
    Microsoft::WRL::ComPtr<IAudioRenderClient> renderClient_;
    uint32_t sampleRate_ = kAudioSampleRate;
    UINT32 bufferFrames_ = 0;
    bool started_ = false;
};

} // namespace wave
