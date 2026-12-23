#pragma once

#include <windows.h>
#include <cstdint>

namespace wave {

void injectMouseMove(uint16_t normX, uint16_t normY, const RECT& monitorRect);
void injectMouseDelta(int16_t dx, int16_t dy);
void injectMouseButton(uint8_t button, bool down, uint16_t normX, uint16_t normY, const RECT& monitorRect);
void injectMouseWheel(int16_t delta, bool horizontal);
void injectKeyEvent(uint16_t vk, uint16_t scan, bool down, bool extended);

} // namespace wave
