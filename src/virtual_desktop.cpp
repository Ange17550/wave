#include "virtual_desktop.hpp"

#include <vector>

namespace wave {

VirtualDesktopHelper::VirtualDesktopHelper() = default;
VirtualDesktopHelper::~VirtualDesktopHelper() = default;

bool VirtualDesktopHelper::init() {
    HRESULT hr = CoCreateInstance(
        CLSID_VirtualDesktopManager,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&vdm_)
    );
    return SUCCEEDED(hr);
}

void VirtualDesktopHelper::sendKeyCombo(const WORD* vks, size_t count) {
    std::vector<INPUT> inputs;
    inputs.reserve(count * 2);

    for (size_t i = 0; i < count; ++i) {
        INPUT in{};
        in.type = INPUT_KEYBOARD;
        in.ki.wVk = vks[i];
        in.ki.wScan = static_cast<WORD>(MapVirtualKeyW(vks[i], MAPVK_VK_TO_VSC));
        inputs.push_back(in);
    }
    for (size_t i = count; i > 0; --i) {
        INPUT in{};
        in.type = INPUT_KEYBOARD;
        in.ki.wVk = vks[i - 1];
        in.ki.wScan = static_cast<WORD>(MapVirtualKeyW(vks[i - 1], MAPVK_VK_TO_VSC));
        in.ki.dwFlags = KEYEVENTF_KEYUP;
        inputs.push_back(in);
    }

    SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
}

bool VirtualDesktopHelper::createAndSwitchToNewDesktop() {
    const WORD combo[] = {VK_LWIN, VK_LCONTROL, 'D'};
    sendKeyCombo(combo, 3);
    createdDesktop_ = true;
    // Allow Windows Explorer / DWM to complete the desktop creation & switch
    Sleep(220);
    return true;
}

void VirtualDesktopHelper::closeCreatedDesktop() {
    if (!createdDesktop_) return;
    const WORD combo[] = {VK_LWIN, VK_LCONTROL, VK_F4};
    sendKeyCombo(combo, 3);
    createdDesktop_ = false;
    Sleep(120);
}

void VirtualDesktopHelper::openTaskView() {
    const WORD combo[] = {VK_LWIN, VK_TAB};
    sendKeyCombo(combo, 2);
}

bool VirtualDesktopHelper::isWindowOnCurrentDesktop(HWND hwnd) const {
    if (!vdm_ || !hwnd) return true;
    BOOL onCurrent = TRUE;
    if (SUCCEEDED(vdm_->IsWindowOnCurrentVirtualDesktop(hwnd, &onCurrent))) {
        return onCurrent != FALSE;
    }
    return true;
}

} // namespace wave
