#include "gamepad.hpp"

#include <ViGEm/Client.h>
#include <xinput.h>
#include <cmath>
#include <cstring>

namespace wave {

namespace {
using FnXInputGetState = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
using FnXInputSetState = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);

void CALLBACK onVigemRumble(PVIGEM_CLIENT, PVIGEM_TARGET, UCHAR largeMotor, UCHAR smallMotor, UCHAR, void* userData) {
    auto* cb = static_cast<GamepadInjector::RumbleCallback*>(userData);
    if (cb && *cb) {
        (*cb)(0, static_cast<uint16_t>(largeMotor) * 257U, static_cast<uint16_t>(smallMotor) * 257U);
    }
}
} // namespace

GamepadReader::GamepadReader() = default;

GamepadReader::~GamepadReader() {
    if (xinputDll_) {
        FreeLibrary(xinputDll_);
        xinputDll_ = nullptr;
    }
}

bool GamepadReader::init() {
    if (xinputDll_) return true;
    xinputDll_ = LoadLibraryW(L"xinput1_4.dll");
    if (!xinputDll_) xinputDll_ = LoadLibraryW(L"xinput9_1_0.dll");
    if (!xinputDll_) return false;

    // Try ordinal 100 (XInputGetStateEx) first to also capture the Xbox One Guide button (0x0400)
    fnGetState_ = reinterpret_cast<void*>(GetProcAddress(xinputDll_, MAKEINTRESOURCEA(100)));
    if (!fnGetState_) {
        fnGetState_ = reinterpret_cast<void*>(GetProcAddress(xinputDll_, "XInputGetState"));
    }
    fnSetState_ = reinterpret_cast<void*>(GetProcAddress(xinputDll_, "XInputSetState"));
    return fnGetState_ != nullptr;
}

bool GamepadReader::poll(uint8_t index, GamepadStatePayload& outState) {
    if (!fnGetState_ || index >= 4) return false;
    XINPUT_STATE st{};
    auto fn = reinterpret_cast<FnXInputGetState>(fnGetState_);
    if (fn(index, &st) != ERROR_SUCCESS) {
        return false;
    }

    outState.index = index;
    outState.buttons = st.Gamepad.wButtons;
    outState.leftTrigger = st.Gamepad.bLeftTrigger;
    outState.rightTrigger = st.Gamepad.bRightTrigger;
    outState.thumbLX = st.Gamepad.sThumbLX;
    outState.thumbLY = st.Gamepad.sThumbLY;
    outState.thumbRX = st.Gamepad.sThumbRX;
    outState.thumbRY = st.Gamepad.sThumbRY;
    return true;
}

void GamepadReader::setRumble(uint8_t index, uint16_t leftMotor, uint16_t rightMotor) {
    if (!fnSetState_ || index >= 4) return;
    XINPUT_VIBRATION vib{};
    vib.wLeftMotorSpeed = leftMotor;
    vib.wRightMotorSpeed = rightMotor;
    auto fn = reinterpret_cast<FnXInputSetState>(fnSetState_);
    fn(index, &vib);
}

GamepadInjector::GamepadInjector() = default;

GamepadInjector::~GamepadInjector() {
    shutdown();
}

bool GamepadInjector::init(RumbleCallback onRumble) {
    onRumble_ = std::move(onRumble);
    usingVigem_ = false;

    auto client = vigem_alloc();
    if (client) {
        if (VIGEM_SUCCESS(vigem_connect(client))) {
            auto target = vigem_target_x360_alloc();
            if (target && VIGEM_SUCCESS(vigem_target_add(client, target))) {
                if (onRumble_) {
                    vigem_target_x360_register_notification(client, target, &onVigemRumble, &onRumble_);
                }
                vigemClient_ = client;
                vigemTargets_[0] = target;
                usingVigem_ = true;
                return true;
            }
            if (target) vigem_target_free(target);
            vigem_disconnect(client);
        }
        vigem_free(client);
    }

    // Fallback mode (SendInput) is always available if ViGEmBus driver isn't installed
    return true;
}

void GamepadInjector::shutdown() {
    if (vigemClient_) {
        auto client = static_cast<PVIGEM_CLIENT>(vigemClient_);
        for (int i = 0; i < 4; ++i) {
            if (vigemTargets_[i]) {
                auto target = static_cast<PVIGEM_TARGET>(vigemTargets_[i]);
                vigem_target_remove(client, target);
                vigem_target_free(target);
                vigemTargets_[i] = nullptr;
            }
        }
        vigem_disconnect(client);
        vigem_free(client);
        vigemClient_ = nullptr;
    }
    usingVigem_ = false;
}

void GamepadInjector::setKey(WORD vk, bool down, bool extended) {
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.wScan = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
    in.ki.dwFlags = (down ? 0 : KEYEVENTF_KEYUP) | (extended ? KEYEVENTF_EXTENDEDKEY : 0);
    SendInput(1, &in, sizeof(INPUT));
}

void GamepadInjector::setMouseBtn(bool left, bool down) {
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = left ? (down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP)
                         : (down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP);
    SendInput(1, &in, sizeof(INPUT));
}

void GamepadInjector::applyState(const GamepadStatePayload& state) {
    if (state.index >= 4) return;

    if (usingVigem_ && vigemClient_) {
        auto client = static_cast<PVIGEM_CLIENT>(vigemClient_);
        if (!vigemTargets_[state.index]) {
            auto target = vigem_target_x360_alloc();
            if (target && VIGEM_SUCCESS(vigem_target_add(client, target))) {
                vigemTargets_[state.index] = target;
            } else if (target) {
                vigem_target_free(target);
            }
        }
        if (vigemTargets_[state.index]) {
            XUSB_REPORT rep{};
            rep.wButtons = state.buttons;
            rep.bLeftTrigger = state.leftTrigger;
            rep.bRightTrigger = state.rightTrigger;
            rep.sThumbLX = state.thumbLX;
            rep.sThumbLY = state.thumbLY;
            rep.sThumbRX = state.thumbRX;
            rep.sThumbRY = state.thumbRY;
            vigem_target_x360_update(client, static_cast<PVIGEM_TARGET>(vigemTargets_[state.index]), rep);
        }
        return;
    }

    if (state.index == 0) {
        applyFallbackSendInput(state);
    }
}

void GamepadInjector::applyFallbackSendInput(const GamepadStatePayload& st) {
    // 1. Right stick -> smooth relative mouse movement
    constexpr int kDeadzone = 7500;
    if (std::abs(st.thumbRX) > kDeadzone || std::abs(st.thumbRY) > kDeadzone) {
        float nx = static_cast<float>(st.thumbRX) / 32767.0f;
        float ny = static_cast<float>(st.thumbRY) / 32767.0f;
        LONG dx = static_cast<LONG>(nx * std::abs(nx) * 18.0f);
        LONG dy = static_cast<LONG>(-ny * std::abs(ny) * 18.0f);
        if (dx != 0 || dy != 0) {
            INPUT in{};
            in.type = INPUT_MOUSE;
            in.mi.dx = dx;
            in.mi.dy = dy;
            in.mi.dwFlags = MOUSEEVENTF_MOVE;
            SendInput(1, &in, sizeof(INPUT));
        }
    }

    // 2. Left stick -> WASD
    bool w = st.thumbLY > 10000;
    bool s = st.thumbLY < -10000;
    bool a = st.thumbLX < -10000;
    bool d = st.thumbLX > 10000;
    if (w != prevW_) { setKey('W', w); prevW_ = w; }
    if (s != prevS_) { setKey('S', s); prevS_ = s; }
    if (a != prevA_) { setKey('A', a); prevA_ = a; }
    if (d != prevD_) { setKey('D', d); prevD_ = d; }

    // 3. Buttons
    auto checkBtn = [&](uint16_t mask, auto onChange) {
        bool now = (st.buttons & mask) != 0;
        bool old = (prevButtons_ & mask) != 0;
        if (now != old) onChange(now);
    };

    checkBtn(XINPUT_GAMEPAD_A, [&](bool down) { setMouseBtn(true, down); });
    checkBtn(XINPUT_GAMEPAD_B, [&](bool down) { setMouseBtn(false, down); });
    checkBtn(XINPUT_GAMEPAD_X, [&](bool down) { setKey(VK_SPACE, down); });
    checkBtn(XINPUT_GAMEPAD_Y, [&](bool down) { setKey(VK_RETURN, down); });
    checkBtn(XINPUT_GAMEPAD_LEFT_SHOULDER, [&](bool down) { setKey(VK_ESCAPE, down); });
    checkBtn(XINPUT_GAMEPAD_RIGHT_SHOULDER, [&](bool down) { setKey(VK_TAB, down); });
    checkBtn(XINPUT_GAMEPAD_DPAD_UP, [&](bool down) { setKey(VK_UP, down, true); });
    checkBtn(XINPUT_GAMEPAD_DPAD_DOWN, [&](bool down) { setKey(VK_DOWN, down, true); });
    checkBtn(XINPUT_GAMEPAD_DPAD_LEFT, [&](bool down) { setKey(VK_LEFT, down, true); });
    checkBtn(XINPUT_GAMEPAD_DPAD_RIGHT, [&](bool down) { setKey(VK_RIGHT, down, true); });
    checkBtn(XINPUT_GAMEPAD_START, [&](bool down) { setKey(VK_LWIN, down, true); });

    // Triggers -> Left/Right click for quick gaming without ViGEmBus
    static bool prevLT = false, prevRT = false;
    bool lt = st.leftTrigger > 80;
    bool rt = st.rightTrigger > 80;
    if (lt != prevLT) { setMouseBtn(false, lt); prevLT = lt; }
    if (rt != prevRT) { setMouseBtn(true, rt); prevRT = rt; }

    prevButtons_ = st.buttons;
}

} // namespace wave
