#pragma once

#include <windows.h>
#include <shobjidl.h>
#include <wrl/client.h>

namespace wave {

class VirtualDesktopHelper {
public:
    VirtualDesktopHelper();
    ~VirtualDesktopHelper();

    bool init();

    // Creates a new Windows Virtual Desktop (Win+Ctrl+D) and switches to it.
    bool createAndSwitchToNewDesktop();

    // Closes the current Windows Virtual Desktop (Win+Ctrl+F4) if we created one.
    void closeCreatedDesktop();

    // Opens Windows Task View / Desktop Selection (Win+Tab).
    void openTaskView();

    // Returns true if hwnd is on the currently active Windows Virtual Desktop.
    bool isWindowOnCurrentDesktop(HWND hwnd) const;

    bool createdDesktop() const { return createdDesktop_; }

private:
    static void sendKeyCombo(const WORD* vks, size_t count);

    Microsoft::WRL::ComPtr<IVirtualDesktopManager> vdm_;
    bool createdDesktop_ = false;
};

} // namespace wave
