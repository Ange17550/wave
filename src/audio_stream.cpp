#include "audio_stream.hpp"

#include <ksmedia.h>
#include <algorithm>
#include <cstring>

namespace wave {

namespace {
WAVEFORMATEX makeTargetPcmFormat(uint32_t sampleRate) {
    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = kAudioChannels;
    wf.nSamplesPerSec = sampleRate;
    wf.wBitsPerSample = kAudioBitsPerSample;
    wf.nBlockAlign = static_cast<WORD>((wf.nChannels * wf.wBitsPerSample) / 8);
    wf.nAvgBytesPerSec = wf.nSamplesPerSec * wf.nBlockAlign;
    wf.cbSize = 0;
    return wf;
}

bool isSilentPcm16(const uint8_t* data, size_t bytes) {
    const auto* samples = reinterpret_cast<const int16_t*>(data);
    const size_t count = bytes / sizeof(int16_t);
    for (size_t i = 0; i < count; i += 4) {
        if (samples[i] > 2 || samples[i] < -2) {
            return false;
        }
    }
    return true;
}
} // namespace

AudioCapture::AudioCapture() = default;

AudioCapture::~AudioCapture() {
    stop();
}

bool AudioCapture::init(bool loopback) {
    stop();

    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator),
        nullptr,
        CLSCTX_ALL,
        IID_PPV_ARGS(&enumerator)
    );
    if (FAILED(hr)) return false;

    Microsoft::WRL::ComPtr<IMMDevice> device;
    hr = enumerator->GetDefaultAudioEndpoint(loopback ? eRender : eCapture,
                                             loopback ? eConsole : eCommunications,
                                             &device);
    if (FAILED(hr)) return false;

    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                          reinterpret_cast<void**>(audioClient_.GetAddressOf()));
    if (FAILED(hr)) return false;

    WAVEFORMATEX* mixFmt = nullptr;
    if (loopback) {
        // Loopback mode does NOT support AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM on Windows;
        // initialize using the device's native mix format and convert to 16-bit stereo in readPcm.
        hr = audioClient_->GetMixFormat(&mixFmt);
        if (FAILED(hr) || !mixFmt) return false;

        srcRate_ = mixFmt->nSamplesPerSec;
        srcChannels_ = std::max<uint16_t>(1, mixFmt->nChannels);
        srcBits_ = mixFmt->wBitsPerSample;
        srcIsFloat_ = (mixFmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT);
        if (mixFmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mixFmt->cbSize >= 22) {
            const auto* wfex = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(mixFmt);
            srcIsFloat_ = (IsEqualGUID(wfex->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) != 0);
        }

        const REFERENCE_TIME bufferDuration = 1000000;
        hr = audioClient_->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK,
                                      bufferDuration, 0, mixFmt, nullptr);
        CoTaskMemFree(mixFmt);
        if (FAILED(hr)) return false;
    } else {
        WAVEFORMATEX wf = makeTargetPcmFormat(kAudioSampleRate);
        srcRate_ = kAudioSampleRate;
        srcChannels_ = kAudioChannels;
        srcBits_ = kAudioBitsPerSample;
        srcIsFloat_ = false;
        const REFERENCE_TIME bufferDuration = 1000000;
        const DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        hr = audioClient_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, bufferDuration, 0, &wf, nullptr);
        if (FAILED(hr)) return false;
    }

    hr = audioClient_->GetService(IID_PPV_ARGS(&captureClient_));
    if (FAILED(hr)) return false;

    hr = audioClient_->Start();
    if (FAILED(hr)) return false;

    started_ = true;
    return true;
}

void AudioCapture::stop() {
    if (audioClient_ && started_) {
        audioClient_->Stop();
    }
    started_ = false;
    captureClient_.Reset();
    audioClient_.Reset();
}

bool AudioCapture::readPcm(std::vector<uint8_t>& outPcm) {
    outPcm.clear();
    if (!started_ || !captureClient_) return false;

    UINT32 packetFrames = 0;
    HRESULT hr = captureClient_->GetNextPacketSize(&packetFrames);
    if (FAILED(hr) || packetFrames == 0) {
        return false;
    }

    const UINT32 srcBytesPerFrame = static_cast<UINT32>(srcChannels_) * (srcBits_ / 8);
    if (srcBytesPerFrame == 0) return false;

    while (packetFrames > 0) {
        BYTE* data = nullptr;
        UINT32 numFrames = 0;
        DWORD flags = 0;
        hr = captureClient_->GetBuffer(&data, &numFrames, &flags, nullptr, nullptr);
        if (FAILED(hr)) break;

        if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT) && data && numFrames > 0) {
            const size_t dstBytes = static_cast<size_t>(numFrames) * 4; // 16-bit stereo
            const size_t oldSize = outPcm.size();
            outPcm.resize(oldSize + dstBytes);
            auto* dst = reinterpret_cast<int16_t*>(outPcm.data() + oldSize);

            if (srcIsFloat_ && srcBits_ == 32) {
                const auto* src = reinterpret_cast<const float*>(data);
                for (UINT32 f = 0; f < numFrames; ++f) {
                    float l = src[f * srcChannels_ + 0];
                    float r = (srcChannels_ >= 2) ? src[f * srcChannels_ + 1] : l;
                    l = std::clamp(l, -1.0f, 1.0f);
                    r = std::clamp(r, -1.0f, 1.0f);
                    dst[f * 2 + 0] = static_cast<int16_t>(l * 32767.0f);
                    dst[f * 2 + 1] = static_cast<int16_t>(r * 32767.0f);
                }
            } else if (!srcIsFloat_ && srcBits_ == 16) {
                const auto* src = reinterpret_cast<const int16_t*>(data);
                for (UINT32 f = 0; f < numFrames; ++f) {
                    int16_t l = src[f * srcChannels_ + 0];
                    int16_t r = (srcChannels_ >= 2) ? src[f * srcChannels_ + 1] : l;
                    dst[f * 2 + 0] = l;
                    dst[f * 2 + 1] = r;
                }
            } else {
                outPcm.resize(oldSize);
            }

            if (outPcm.size() > oldSize && isSilentPcm16(outPcm.data() + oldSize, outPcm.size() - oldSize)) {
                outPcm.resize(oldSize);
            }
        }

        captureClient_->ReleaseBuffer(numFrames);

        packetFrames = 0;
        if (FAILED(captureClient_->GetNextPacketSize(&packetFrames))) {
            break;
        }
    }

    return !outPcm.empty();
}

AudioPlayer::AudioPlayer() = default;

AudioPlayer::~AudioPlayer() {
    stop();
}

bool AudioPlayer::init(uint32_t sampleRate) {
    stop();
    sampleRate_ = sampleRate ? sampleRate : kAudioSampleRate;

    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator),
        nullptr,
        CLSCTX_ALL,
        IID_PPV_ARGS(&enumerator)
    );
    if (FAILED(hr)) return false;

    Microsoft::WRL::ComPtr<IMMDevice> device;
    hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    if (FAILED(hr)) return false;

    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                          reinterpret_cast<void**>(audioClient_.GetAddressOf()));
    if (FAILED(hr)) return false;

    WAVEFORMATEX wf = makeTargetPcmFormat(sampleRate_);
    const REFERENCE_TIME bufferDuration = 2000000; // 200 ms for glitch-free high-quality playback
    const DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                        AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;

    hr = audioClient_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, bufferDuration, 0, &wf, nullptr);
    if (FAILED(hr)) return false;

    hr = audioClient_->GetBufferSize(&bufferFrames_);
    if (FAILED(hr) || bufferFrames_ == 0) return false;

    hr = audioClient_->GetService(IID_PPV_ARGS(&renderClient_));
    if (FAILED(hr)) return false;

    hr = audioClient_->Start();
    if (FAILED(hr)) return false;

    started_ = true;
    return true;
}

void AudioPlayer::stop() {
    if (audioClient_ && started_) {
        audioClient_->Stop();
    }
    started_ = false;
    renderClient_.Reset();
    audioClient_.Reset();
    bufferFrames_ = 0;
}

void AudioPlayer::writePcm(const uint8_t* data, size_t sizeBytes) {
    if (!started_ || !audioClient_ || !renderClient_ || !data || sizeBytes == 0) return;

    constexpr size_t kBytesPerFrame = kAudioChannels * (kAudioBitsPerSample / 8);
    const UINT32 totalFrames = static_cast<UINT32>(sizeBytes / kBytesPerFrame);
    if (totalFrames == 0) return;

    UINT32 padding = 0;
    if (FAILED(audioClient_->GetCurrentPadding(&padding))) return;

    // Ultra-low latency gaming audio: allow up to 45ms queued
    const UINT32 maxQueueFrames = (sampleRate_ * 45) / 1000;
    if (padding > maxQueueFrames) {
        return;
    }

    const UINT32 available = (bufferFrames_ > padding) ? (bufferFrames_ - padding) : 0;
    const UINT32 framesToWrite = std::min(totalFrames, available);
    if (framesToWrite == 0) return;

    BYTE* dst = nullptr;
    if (SUCCEEDED(renderClient_->GetBuffer(framesToWrite, &dst)) && dst) {
        std::memcpy(dst, data, static_cast<size_t>(framesToWrite) * kBytesPerFrame);
        renderClient_->ReleaseBuffer(framesToWrite, 0);
    }
}

} // namespace wave
