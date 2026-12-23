#include "input_inject.hpp"

#include <algorithm>

namespace wave {

namespace {
POINT mapMonitorNormToPixel(uint16_t normX, uint16_t normY, const RECT& monitorRect) {
    const int monW = std::max<int>(1, monitorRect.right - monitorRect.left);
    const int monH = std::max<int>(1, monitorRect.bottom - monitorRect.top);

    const int px = monitorRect.left + static_cast<int>((static_cast<uint32_t>(normX) * static_cast<uint32_t>(monW - 1)) / 65535U);
    const int py = monitorRect.top + static_cast<int>((static_cast<uint32_t>(normY) * static_cast<uint32_t>(monH - 1)) / 65535U);
    return {px, py};
}
} // namespace

void injectMouseMove(uint16_t normX, uint16_t normY, const RECT& monitorRect) {
    POINT pt = mapMonitorNormToPixel(normX, normY, monitorRect);
    SetCursorPos(pt.x, pt.y);
}

void injectMouseDelta(int16_t dx, int16_t dy) {
    if (dx == 0 && dy == 0) return;
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dx = dx;
    in.mi.dy = dy;
    in.mi.dwFlags = MOUSEEVENTF_MOVE;
    SendInput(1, &in, sizeof(INPUT));
}

void injectMouseButton(uint8_t button, bool down, uint16_t normX, uint16_t normY, const RECT& monitorRect) {
    DWORD flag = 0;
    if (button == 0) {
        flag = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
    } else if (button == 1) {
        flag = down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
    } else if (button == 2) {
        flag = down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
    } else {
        return;
    }

    POINT pt = mapMonitorNormToPixel(normX, normY, monitorRect);
    SetCursorPos(pt.x, pt.y);

    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = flag;
    SendInput(1, &in, sizeof(INPUT));
}

void injectMouseWheel(int16_t delta, bool horizontal) {
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.mouseData = static_cast<DWORD>(static_cast<int32_t>(delta));
    in.mi.dwFlags = horizontal ? MOUSEEVENTF_HWHEEL : MOUSEEVENTF_WHEEL;
    SendInput(1, &in, sizeof(INPUT));
}

void injectKeyEvent(uint16_t vk, uint16_t scan, bool down, bool extended) {
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.wScan = scan ? scan : static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
    in.ki.dwFlags = 0;
    if (!down) in.ki.dwFlags |= KEYEVENTF_KEYUP;
    if (extended) in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    SendInput(1, &in, sizeof(INPUT));
}

} // namespace wave
