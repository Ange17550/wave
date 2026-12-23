#pragma once

#include "network.hpp"
#include "virtual_desktop.hpp"

#include <windows.h>
#include <shellapi.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace wave {

class ClientWindow {
public:
    ClientWindow();
    ~ClientWindow();

    bool run(const std::string& hostIp, uint16_t port, const std::string& pin,
             bool useVirtualDesktop, int initialQualityPreset, std::wstring& outError);

private:
    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK lowLevelKeyProc(int nCode, WPARAM wParam, LPARAM lParam);

    LRESULT handleMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    bool ensureD2DResources();
    void releaseD2DResources();
    void onRender();
    void receiverLoop();
    void pingLoop();
    bool mapClientToNorm(int x, int y, uint16_t& outNormX, uint16_t& outNormY) const;
    D2D1_RECT_F computeImageRect(float clientW, float clientH) const;
    void updateHudRects(int clientW);
    void applyQualityPreset(int preset);
    void releaseRemoteModifiers();
    void toggleFullscreen();
    void toggleGameMouseMode(bool enable);
    void sendRemoteTaskMgr();
    void gamepadLoop();
    void micLoop();
    void sendDroppedFiles(HDROP hDrop);

    static ClientWindow* activeInstance_;

    HWND hwnd_ = nullptr;
    HHOOK keyHook_ = nullptr;
    TcpSocket sock_;
    VirtualDesktopHelper vdm_;

    std::string hostIp_;
    std::wstring hostIpWide_;
    std::wstring remoteNameWide_;
    uint16_t remoteWidth_ = 1920;
    uint16_t remoteHeight_ = 1080;
    uint8_t monitorCount_ = 1;
    uint8_t currentMonitor_ = 0;
    int qualityPreset_ = 1; // 0=Rapide, 1=Equilibre, 2=Ultra

    std::atomic<bool> running_{false};
    std::thread recvThread_;
    std::thread pingThread_;
    std::thread gamepadThread_;
    std::thread micThread_;

    std::mutex frameMutex_;
    std::vector<uint8_t> frameBgra_;
    uint16_t frameW_ = 0;
    uint16_t frameH_ = 0;
    bool frameDirty_ = false;
    bool fullDirty_ = false;
    D2D1_RECT_U dirtyBox_{0, 0, 0, 0};

    std::mutex clipMutex_;
    std::string lastClipText_;

    std::atomic<int> fps_{0};
    std::atomic<int> rttMs_{0};
    std::atomic<int> kbps_{0};
    std::atomic<int> frameCounter_{0};
    std::atomic<uint64_t> bytesCounter_{0};
    std::atomic<bool> renderPending_{false};
    std::atomic<bool> audioMuted_{false};
    std::atomic<bool> micEnabled_{false};
    std::atomic<bool> useH264_{false};
    bool h264Supported_ = false;
    bool isFullscreen_ = true;
    bool gameMouseMode_ = false;
    uint32_t nextTransferId_ = 1;
    std::atomic<uint16_t> rumbleLeft_{0};
    std::atomic<uint16_t> rumbleRight_{0};

    // Direct2D / DirectWrite resources
    Microsoft::WRL::ComPtr<ID2D1Factory> d2dFactory_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwriteFactory_;
    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> renderTarget_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap> frameBitmap_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> hudTextFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> waitTextFormat_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brHudBg_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brHudBorder_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brBtn_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brAccent_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brRed_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brTxt_;
    uint16_t bitmapW_ = 0;
    uint16_t bitmapH_ = 0;

    // Auto-hide HUD state
    bool hudVisible_ = true;
    bool hudPinned_ = false;
    uint64_t lastHudHoverMs_ = 0;

    RECT hudRect_{};
    RECT btnMonitorRect_{};
    RECT btnAudioRect_{};
    RECT btnMicRect_{};
    RECT btnCodecRect_{};
    RECT btnGameMouseRect_{};
    RECT btnQualityRect_{};
    RECT btnTaskMgrRect_{};
    RECT btnFullscreenRect_{};
    RECT btnDesktopsRect_{};
    RECT btnPinRect_{};
    RECT btnDisconnectRect_{};
};

} // namespace wave
