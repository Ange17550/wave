#pragma once

#include "protocol.hpp"
#include <windows.h>
#include <cstdint>
#include <functional>

namespace wave {

class GamepadReader {
public:
    GamepadReader();
    ~GamepadReader();

    bool init();
    bool poll(uint8_t index, GamepadStatePayload& outState);
    void setRumble(uint8_t index, uint16_t leftMotor, uint16_t rightMotor);

private:
    HMODULE xinputDll_ = nullptr;
    void* fnGetState_ = nullptr;
    void* fnSetState_ = nullptr;
};

class GamepadInjector {
public:
    using RumbleCallback = std::function<void(uint8_t index, uint16_t left, uint16_t right)>;

    GamepadInjector();
    ~GamepadInjector();

    bool init(RumbleCallback onRumble = nullptr);
    void shutdown();

    void applyState(const GamepadStatePayload& state);
    bool isNativeVigem() const { return usingVigem_; }

private:
    void applyFallbackSendInput(const GamepadStatePayload& state);
    static void setKey(WORD vk, bool down, bool extended = false);
    static void setMouseBtn(bool left, bool down);

    bool usingVigem_ = false;
    HMODULE vigemDll_ = nullptr;
    void* vigemClient_ = nullptr;
    void* vigemTargets_[4]{};
    RumbleCallback onRumble_;

    // Fallback state tracking for controller 0
    uint16_t prevButtons_ = 0;
    bool prevW_ = false, prevA_ = false, prevS_ = false, prevD_ = false;
};

} // namespace wave
