#pragma once

#include <cstdint>

namespace wave {

constexpr uint32_t kProtocolMagic = 0x57415645; // "WAVE"
constexpr uint16_t kProtocolVersion = 1;
constexpr uint16_t kDefaultPort = 45678;
constexpr uint16_t kDiscoveryPort = 45679;
constexpr uint32_t kDiscoveryMagic = 0x57445343; // "WDSC"

enum class PacketType : uint16_t {
    Hello = 1,
    AuthResult = 2,
    Frame = 3,
    MouseMove = 4,
    MouseButton = 5,
    MouseWheel = 6,
    KeyEvent = 7,
    Ping = 8,
    Pong = 9,
    ClipboardText = 10,
    QualityConfig = 11,
    SwitchMonitor = 12,
    AudioFrame = 13,
    FrameRect = 14,
    GamepadState = 15,
    GamepadRumble = 16,
    FileBegin = 17,
    FileChunk = 18,
    FileEnd = 19,
    MicAudioFrame = 20,
    H264Frame = 21,
    MouseDelta = 22,
};

#pragma pack(push, 1)

struct PacketHeader {
    uint32_t magic = kProtocolMagic;
    uint16_t version = kProtocolVersion;
    uint16_t type = 0;
    uint32_t payloadSize = 0;
};

struct HelloPayload {
    char pin[32]{};
    uint8_t clientNonce[16]{};
};

struct AuthResultPayload {
    uint8_t ok = 0;
    uint16_t screenWidth = 0;
    uint16_t screenHeight = 0;
    uint8_t monitorCount = 1;
    uint8_t encryptionEnabled = 0;
    uint8_t h264Supported = 0;
    uint8_t serverNonce[16]{};
    char hostName[64]{};
    char message[64]{};
};

struct FramePayloadHeader {
    uint16_t width = 0;
    uint16_t height = 0;
    uint64_t timestampMs = 0;
};

struct FrameRectPayloadHeader {
    uint16_t x = 0;
    uint16_t y = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    uint16_t fullWidth = 0;
    uint16_t fullHeight = 0;
    uint64_t timestampMs = 0;
};

struct MouseMovePayload {
    uint16_t normX = 0; // 0..65535
    uint16_t normY = 0; // 0..65535
};

struct MouseDeltaPayload {
    int16_t dx = 0;
    int16_t dy = 0;
};

struct MouseButtonPayload {
    uint8_t button = 0; // 0=left, 1=right, 2=middle
    uint8_t down = 0;   // 1=down, 0=up
    uint16_t normX = 0;
    uint16_t normY = 0;
};

struct MouseWheelPayload {
    int16_t delta = 0;
    uint8_t horizontal = 0;
};

struct KeyEventPayload {
    uint16_t vk = 0;
    uint16_t scan = 0;
    uint8_t down = 0;     // 1=down, 0=up
    uint8_t extended = 0; // 1=extended key
};

struct PingPayload {
    uint64_t timestampMs = 0;
};

struct QualityConfigPayload {
    uint8_t jpegQuality = 75; // 10..95
    uint8_t targetFps = 60;   // 15..60
    uint8_t useH264 = 0;      // 0=JPEG Delta, 1=H.264
};

struct SwitchMonitorPayload {
    uint8_t monitorIndex = 0;
};

struct AudioFrameHeader {
    uint32_t sampleRate = 48000;
    uint16_t channels = 2;
    uint16_t bitsPerSample = 16;
};

struct GamepadStatePayload {
    uint8_t index = 0;
    uint16_t buttons = 0;
    uint8_t leftTrigger = 0;
    uint8_t rightTrigger = 0;
    int16_t thumbLX = 0;
    int16_t thumbLY = 0;
    int16_t thumbRX = 0;
    int16_t thumbRY = 0;
};

struct GamepadRumblePayload {
    uint8_t index = 0;
    uint16_t leftMotor = 0;
    uint16_t rightMotor = 0;
};

struct FileBeginPayload {
    uint32_t transferId = 0;
    uint64_t totalSize = 0;
    char fileName[256]{};
};

struct FileChunkPayloadHeader {
    uint32_t transferId = 0;
};

struct FileEndPayload {
    uint32_t transferId = 0;
};

struct DiscoveryProbe {
    uint32_t magic = kDiscoveryMagic;
    uint16_t version = kProtocolVersion;
};

struct DiscoveryReply {
    uint32_t magic = kDiscoveryMagic;
    uint16_t version = kProtocolVersion;
    uint16_t tcpPort = kDefaultPort;
    uint16_t screenWidth = 0;
    uint16_t screenHeight = 0;
    uint8_t requiresPin = 0;
    char computerName[64]{};
};

#pragma pack(pop)

} // namespace wave
