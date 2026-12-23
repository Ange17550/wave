#include "client_window.hpp"

#include "audio_stream.hpp"
#include "clipboard.hpp"
#include "crypto.hpp"
#include "gamepad.hpp"
#include "h264_codec.hpp"
#include "image_codec.hpp"

#include <objbase.h>
#include <shellapi.h>
#include <windowsx.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace wave {

namespace {
constexpr UINT WM_APP_FRAME_READY = WM_APP + 1;
constexpr UINT WM_APP_DISCONNECTED = WM_APP + 2;
constexpr UINT WM_APP_CLIPBOARD_IN = WM_APP + 3;
constexpr UINT_PTR kTimerStatsId = 1;

std::wstring toWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring out(len > 0 ? len - 1 : 0, L'\0');
    if (len > 1) {
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), len);
    }
    return out;
}

uint64_t nowMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()
        ).count()
    );
}

D2D1_RECT_F toD2DRect(const RECT& r) {
    return D2D1::RectF(
        static_cast<float>(r.left),
        static_cast<float>(r.top),
        static_cast<float>(r.right),
        static_cast<float>(r.bottom)
    );
}
} // namespace

ClientWindow* ClientWindow::activeInstance_ = nullptr;

ClientWindow::ClientWindow() = default;

ClientWindow::~ClientWindow() {
    if (keyHook_) {
        UnhookWindowsHookEx(keyHook_);
        keyHook_ = nullptr;
    }
    releaseD2DResources();
    activeInstance_ = nullptr;
}

bool ClientWindow::ensureD2DResources() {
    if (!d2dFactory_) {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2dFactory_.GetAddressOf()))) {
            return false;
        }
    }
    if (!dwriteFactory_) {
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(dwriteFactory_.GetAddressOf())))) {
            return false;
        }
        dwriteFactory_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                         DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                         12.5f, L"fr-FR", &hudTextFormat_);
        if (hudTextFormat_) {
            hudTextFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            hudTextFormat_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            hudTextFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
        dwriteFactory_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                         DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                         18.0f, L"fr-FR", &waitTextFormat_);
        if (waitTextFormat_) {
            waitTextFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            waitTextFormat_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    }
    if (!renderTarget_ && hwnd_) {
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        D2D1_SIZE_U size = D2D1::SizeU(
            static_cast<UINT32>(std::max<LONG>(1, rc.right - rc.left)),
            static_cast<UINT32>(std::max<LONG>(1, rc.bottom - rc.top))
        );
        D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties();
        rtProps.dpiX = 96.0f;
        rtProps.dpiY = 96.0f;
        D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps =
            D2D1::HwndRenderTargetProperties(hwnd_, size, D2D1_PRESENT_OPTIONS_IMMEDIATELY);
        if (FAILED(d2dFactory_->CreateHwndRenderTarget(rtProps, hwndProps, &renderTarget_))) {
            return false;
        }
        renderTarget_->CreateSolidColorBrush(D2D1::ColorF(0.07f, 0.09f, 0.13f, 0.92f), &brHudBg_);
        renderTarget_->CreateSolidColorBrush(D2D1::ColorF(0.20f, 0.25f, 0.36f, 0.95f), &brHudBorder_);
        renderTarget_->CreateSolidColorBrush(D2D1::ColorF(0.17f, 0.21f, 0.30f, 1.0f), &brBtn_);
        renderTarget_->CreateSolidColorBrush(D2D1::ColorF(0.23f, 0.51f, 0.96f, 1.0f), &brAccent_);
        renderTarget_->CreateSolidColorBrush(D2D1::ColorF(0.82f, 0.20f, 0.24f, 1.0f), &brRed_);
        renderTarget_->CreateSolidColorBrush(D2D1::ColorF(0.94f, 0.96f, 0.99f, 1.0f), &brTxt_);
    }
    return renderTarget_ != nullptr;
}

void ClientWindow::releaseD2DResources() {
    brHudBg_.Reset();
    brHudBorder_.Reset();
    brBtn_.Reset();
    brAccent_.Reset();
    brRed_.Reset();
    brTxt_.Reset();
    frameBitmap_.Reset();
    renderTarget_.Reset();
    bitmapW_ = 0;
    bitmapH_ = 0;
}

void ClientWindow::releaseRemoteModifiers() {
    const WORD mods[] = {
        VK_LCONTROL, VK_RCONTROL,
        VK_LMENU, VK_RMENU,
        VK_LSHIFT, VK_RSHIFT,
        VK_LWIN, VK_RWIN
    };
    for (WORD vk : mods) {
        KeyEventPayload pkt{};
        pkt.vk = vk;
        pkt.scan = static_cast<uint16_t>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
        pkt.down = 0;
        pkt.extended = (vk == VK_RCONTROL || vk == VK_RMENU || vk == VK_LWIN || vk == VK_RWIN) ? 1 : 0;
        sock_.sendPacket(PacketType::KeyEvent, &pkt, sizeof(pkt));
    }
}

void ClientWindow::applyQualityPreset(int preset) {
    qualityPreset_ = preset % 3;
    QualityConfigPayload q{};
    if (qualityPreset_ == 0) {
        q.jpegQuality = 55;
        q.targetFps = 120;
    } else if (qualityPreset_ == 1) {
        q.jpegQuality = 75;
        q.targetFps = 120;
    } else {
        q.jpegQuality = 90;
        q.targetFps = 120;
    }
    q.useH264 = useH264_.load() ? 1 : 0;
    sock_.sendPacket(PacketType::QualityConfig, &q, sizeof(q));
}

void ClientWindow::toggleFullscreen() {
    if (!hwnd_) return;
    isFullscreen_ = !isFullscreen_;
    if (isFullscreen_) {
        SetWindowLongPtrW(hwnd_, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        int sw = GetSystemMetrics(SM_CXSCREEN);
        int sh = GetSystemMetrics(SM_CYSCREEN);
        SetWindowPos(hwnd_, nullptr, 0, 0, sw, sh, SWP_FRAMECHANGED | SWP_NOZORDER);
    } else {
        SetWindowLongPtrW(hwnd_, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        int sw = GetSystemMetrics(SM_CXSCREEN);
        int sh = GetSystemMetrics(SM_CYSCREEN);
        int ww = std::min(1280, sw - 80);
        int wh = std::min(760, sh - 80);
        SetWindowPos(hwnd_, nullptr, (sw - ww) / 2, (sh - wh) / 2, ww, wh, SWP_FRAMECHANGED | SWP_NOZORDER);
    }
}

void ClientWindow::toggleGameMouseMode(bool enable) {
    if (enable == gameMouseMode_) return;
    gameMouseMode_ = enable;
    if (gameMouseMode_ && hwnd_) {
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        POINT tl{rc.left, rc.top};
        POINT br{rc.right, rc.bottom};
        ClientToScreen(hwnd_, &tl);
        ClientToScreen(hwnd_, &br);
        RECT clip{tl.x, tl.y, br.x, br.y};
        ClipCursor(&clip);
        while (ShowCursor(FALSE) >= 0) {}
        hudVisible_ = false;
    } else {
        ClipCursor(nullptr);
        while (ShowCursor(TRUE) < 0) {}
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void ClientWindow::sendRemoteTaskMgr() {
    auto sendK = [&](WORD vk, bool down, bool ext) {
        KeyEventPayload p{};
        p.vk = vk;
        p.scan = static_cast<uint16_t>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
        p.down = down ? 1 : 0;
        p.extended = ext ? 1 : 0;
        sock_.sendPacket(PacketType::KeyEvent, &p, sizeof(p));
    };
    sendK(VK_LCONTROL, true, false);
    sendK(VK_LSHIFT, true, false);
    sendK(VK_ESCAPE, true, false);
    sendK(VK_ESCAPE, false, false);
    sendK(VK_LSHIFT, false, false);
    sendK(VK_LCONTROL, false, false);
}

bool ClientWindow::run(const std::string& hostIp, uint16_t port, const std::string& pin,
                       bool useVirtualDesktop, int initialQualityPreset, std::wstring& outError) {
    hostIp_ = hostIp;
    hostIpWide_ = toWide(hostIp);
    qualityPreset_ = std::clamp(initialQualityPreset, 0, 2);

    if (!sock_.connectTo(hostIp, port, 5000)) {
        outError = L"Impossible de se connecter à " + hostIpWide_ + L":" + std::to_wstring(port);
        return false;
    }

    HelloPayload hello{};
    strncpy_s(hello.pin, pin.c_str(), _TRUNCATE);
    SessionCipher::generateRandomBytes(hello.clientNonce, sizeof(hello.clientNonce));
    if (!sock_.sendPacket(PacketType::Hello, &hello, sizeof(hello))) {
        outError = L"Échec de l'envoi du handshake.";
        sock_.close();
        return false;
    }

    sock_.setRecvTimeout(5000);
    PacketType type{};
    std::vector<uint8_t> payload;
    if (!sock_.recvPacket(type, payload) || type != PacketType::AuthResult || payload.size() < sizeof(AuthResultPayload)) {
        outError = L"Réponse invalide du PC distant.";
        sock_.close();
        return false;
    }

    AuthResultPayload auth{};
    std::memcpy(&auth, payload.data(), sizeof(auth));
    auth.message[sizeof(auth.message) - 1] = '\0';
    auth.hostName[sizeof(auth.hostName) - 1] = '\0';
    if (!auth.ok) {
        outError = L"Connexion refusée : " + toWide(auth.message);
        sock_.close();
        return false;
    }

    if (auth.encryptionEnabled) {
        sock_.enableEncryption(pin, hello.clientNonce, auth.serverNonce);
    }
    sock_.setRecvTimeout(0);
    remoteWidth_ = auth.screenWidth ? auth.screenWidth : 1920;
    remoteHeight_ = auth.screenHeight ? auth.screenHeight : 1080;
    monitorCount_ = std::max<uint8_t>(1, auth.monitorCount);
    h264Supported_ = (auth.h264Supported != 0);
    useH264_.store(false);
    remoteNameWide_ = auth.hostName[0] ? toWide(auth.hostName) : hostIpWide_;

    applyQualityPreset(qualityPreset_);

    vdm_.init();
    if (useVirtualDesktop) {
        vdm_.createAndSwitchToNewDesktop();
    }

    HINSTANCE hInst = GetModuleHandleW(nullptr);
    HICON hWaveIcon = LoadIconW(hInst, MAKEINTRESOURCEW(100));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &ClientWindow::wndProc;
    wc.hInstance = hInst;
    wc.hIcon = hWaveIcon;
    wc.hIconSm = hWaveIcon;
    wc.hCursor = nullptr;
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"WaveRemoteViewerClass";
    RegisterClassExW(&wc);

    int screenW = GetSystemMetrics(SM_CXSCREEN);
    int screenH = GetSystemMetrics(SM_CYSCREEN);
    std::wstring title = L"Wave — " + remoteNameWide_ + L" (" + hostIpWide_ + L")";

    activeInstance_ = this;
    hwnd_ = CreateWindowExW(
        WS_EX_APPWINDOW,
        wc.lpszClassName,
        title.c_str(),
        WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU | WS_VISIBLE,
        0, 0, screenW, screenH,
        nullptr, nullptr, hInst, this
    );

    if (!hwnd_) {
        outError = L"Impossible de créer la fenêtre de visualisation.";
        sock_.close();
        vdm_.closeCreatedDesktop();
        return false;
    }

    hudVisible_ = true;
    lastHudHoverMs_ = nowMs();
    updateHudRects(screenW);
    SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);

    DragAcceptFiles(hwnd_, TRUE);
    AddClipboardFormatListener(hwnd_);

    RAWINPUTDEVICE rid{};
    rid.usUsagePage = 0x01; // Generic Desktop Controls
    rid.usUsage = 0x02;     // Mouse
    rid.dwFlags = 0;
    rid.hwndTarget = hwnd_;
    RegisterRawInputDevices(&rid, 1, sizeof(rid));

    keyHook_ = SetWindowsHookExW(WH_KEYBOARD_LL, &ClientWindow::lowLevelKeyProc, GetModuleHandleW(nullptr), 0);

    running_.store(true);
    recvThread_ = std::thread(&ClientWindow::receiverLoop, this);
    pingThread_ = std::thread(&ClientWindow::pingLoop, this);
    gamepadThread_ = std::thread(&ClientWindow::gamepadLoop, this);
    micThread_ = std::thread(&ClientWindow::micLoop, this);
    SetTimer(hwnd_, kTimerStatsId, 500, nullptr);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    running_.store(false);
    sock_.close();
    if (recvThread_.joinable()) recvThread_.join();
    if (pingThread_.joinable()) pingThread_.join();
    if (gamepadThread_.joinable()) gamepadThread_.join();
    if (micThread_.joinable()) micThread_.join();

    if (keyHook_) {
        UnhookWindowsHookEx(keyHook_);
        keyHook_ = nullptr;
    }

    releaseD2DResources();
    vdm_.closeCreatedDesktop();
    return true;
}

LRESULT CALLBACK ClientWindow::wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    ClientWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<ClientWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<ClientWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        return self->handleMessage(msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK ClientWindow::lowLevelKeyProc(int nCode, WPARAM wParam, LPARAM lParam) {
    ClientWindow* self = activeInstance_;
    if (nCode == HC_ACTION && self && self->running_.load() && self->hwnd_) {
        if (GetForegroundWindow() == self->hwnd_ && self->vdm_.isWindowOnCurrentDesktop(self->hwnd_)) {
            auto* kb = reinterpret_cast<KBDLLHOOKSTRUCT*>(lParam);
            const bool isDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
            const bool isUp = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);

            const bool winHeld = (GetAsyncKeyState(VK_LWIN) & 0x8000) || (GetAsyncKeyState(VK_RWIN) & 0x8000);
            const bool ctrlHeld = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool altHeld = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;

            if (winHeld && (kb->vkCode == VK_TAB || kb->vkCode == VK_LWIN || kb->vkCode == VK_RWIN)) {
                if (kb->vkCode == VK_TAB) {
                    self->releaseRemoteModifiers();
                }
                return CallNextHookEx(nullptr, nCode, wParam, lParam);
            }
            if (winHeld && ctrlHeld &&
                (kb->vkCode == VK_LEFT || kb->vkCode == VK_RIGHT || kb->vkCode == 'D' || kb->vkCode == VK_F4)) {
                self->releaseRemoteModifiers();
                return CallNextHookEx(nullptr, nCode, wParam, lParam);
            }

            if (isDown && ctrlHeld && altHeld && kb->vkCode == 'Q') {
                PostMessageW(self->hwnd_, WM_CLOSE, 0, 0);
                return 1;
            }

            // Toggle Raw Mouse Game Mode with F8
            if (isDown && kb->vkCode == VK_F8) {
                PostMessageW(self->hwnd_, WM_APP + 20, 0, 0);
                return 1;
            }

            if (isDown || isUp) {
                KeyEventPayload pkt{};
                pkt.vk = static_cast<uint16_t>(kb->vkCode);
                pkt.scan = static_cast<uint16_t>(kb->scanCode);
                pkt.down = isDown ? 1 : 0;
                pkt.extended = (kb->flags & LLKHF_EXTENDED) ? 1 : 0;
                self->sock_.sendPacket(PacketType::KeyEvent, &pkt, sizeof(pkt));
                return 1;
            }
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

LRESULT ClientWindow::handleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) {
                POINT pt{};
                GetCursorPos(&pt);
                ScreenToClient(hwnd_, &pt);
                if (!gameMouseMode_ && hudVisible_ && PtInRect(&hudRect_, pt)) {
                    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
                } else {
                    SetCursor(nullptr);
                }
                return TRUE;
            }
            return DefWindowProcW(hwnd_, msg, wParam, lParam);

        case WM_KILLFOCUS:
            toggleGameMouseMode(false);
            releaseRemoteModifiers();
            return 0;

        case WM_APP + 20:
            toggleGameMouseMode(!gameMouseMode_);
            return 0;

        case WM_INPUT: {
            if (gameMouseMode_) {
                UINT dwSize = sizeof(RAWINPUT);
                RAWINPUT raw{};
                if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT,
                                    &raw, &dwSize, sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1)) {
                    if (raw.header.dwType == RIM_TYPEMOUSE && (raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0) {
                        int16_t dx = static_cast<int16_t>(std::clamp<LONG>(raw.data.mouse.lLastX, -32767, 32767));
                        int16_t dy = static_cast<int16_t>(std::clamp<LONG>(raw.data.mouse.lLastY, -32767, 32767));
                        if (dx != 0 || dy != 0) {
                            MouseDeltaPayload pkt{dx, dy};
                            sock_.sendPacket(PacketType::MouseDelta, &pkt, sizeof(pkt));
                        }
                    }
                }
            }
            return 0;
        }

        case WM_SIZE:
            updateHudRects(LOWORD(lParam));
            if (renderTarget_) {
                renderTarget_->Resize(D2D1::SizeU(
                    std::max<UINT32>(1, LOWORD(lParam)),
                    std::max<UINT32>(1, HIWORD(lParam))
                ));
            }
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;

        case WM_TIMER:
            if (wParam == kTimerStatsId) {
                static int tick = 0;
                if (++tick % 2 == 0) {
                    fps_.store(frameCounter_.exchange(0));
                    uint64_t bytes = bytesCounter_.exchange(0);
                    kbps_.store(static_cast<int>((bytes * 8) / 1000));
                }
                if (!hudPinned_ && hudVisible_ && (nowMs() - lastHudHoverMs_ > 2500)) {
                    hudVisible_ = false;
                }
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;

        case WM_APP_FRAME_READY:
            renderPending_.store(false);
            onRender();
            return 0;

        case WM_APP_CLIPBOARD_IN: {
            auto* txtPtr = reinterpret_cast<std::string*>(lParam);
            if (txtPtr) {
                {
                    std::lock_guard<std::mutex> lock(clipMutex_);
                    lastClipText_ = *txtPtr;
                }
                writeClipboardTextUtf8(*txtPtr);
                delete txtPtr;
            }
            return 0;
        }

        case WM_CLIPBOARDUPDATE: {
            if (running_.load()) {
                std::string txt;
                if (readClipboardTextUtf8(txt) && !txt.empty() && txt.size() <= 512 * 1024) {
                    bool changed = false;
                    {
                        std::lock_guard<std::mutex> lock(clipMutex_);
                        if (txt != lastClipText_) {
                            lastClipText_ = txt;
                            changed = true;
                        }
                    }
                    if (changed) {
                        sock_.sendPacket(PacketType::ClipboardText, txt.data(), static_cast<uint32_t>(txt.size()));
                    }
                }
            }
            return 0;
        }

        case WM_DROPFILES: {
            HDROP hDrop = reinterpret_cast<HDROP>(wParam);
            sendDroppedFiles(hDrop);
            DragFinish(hDrop);
            return 0;
        }

        case WM_APP_DISCONNECTED:
            MessageBoxW(hwnd_, L"La connexion avec le PC distant a été interrompue.", L"Wave", MB_OK | MB_ICONINFORMATION);
            DestroyWindow(hwnd_);
            return 0;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd_, &ps);
            onRender();
            EndPaint(hwnd_, &ps);
            return 0;
        }

        case WM_MOUSEMOVE: {
            int x = GET_X_LPARAM(lParam);
            int y = GET_Y_LPARAM(lParam);
            POINT pt{x, y};

            if (gameMouseMode_) {
                return 0;
            }
            if (y <= 38 || (hudVisible_ && PtInRect(&hudRect_, pt))) {
                bool wasHidden = !hudVisible_;
                hudVisible_ = true;
                lastHudHoverMs_ = nowMs();
                if (wasHidden) InvalidateRect(hwnd_, nullptr, FALSE);
                if (hudVisible_ && PtInRect(&hudRect_, pt)) return 0;
            }

            uint16_t nx = 0, ny = 0;
            if (mapClientToNorm(x, y, nx, ny)) {
                MouseMovePayload pkt{nx, ny};
                sock_.sendPacket(PacketType::MouseMove, &pkt, sizeof(pkt));
            }
            return 0;
        }

        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONUP: {
            int x = GET_X_LPARAM(lParam);
            int y = GET_Y_LPARAM(lParam);
            POINT pt{x, y};

            if (msg == WM_LBUTTONDOWN && hudVisible_ && PtInRect(&hudRect_, pt)) {
                lastHudHoverMs_ = nowMs();
                if (monitorCount_ > 1 && PtInRect(&btnMonitorRect_, pt)) {
                    currentMonitor_ = static_cast<uint8_t>((currentMonitor_ + 1) % monitorCount_);
                    SwitchMonitorPayload sm{currentMonitor_};
                    sock_.sendPacket(PacketType::SwitchMonitor, &sm, sizeof(sm));
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    return 0;
                }
                if (PtInRect(&btnAudioRect_, pt)) {
                    audioMuted_.store(!audioMuted_.load());
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    return 0;
                }
                if (PtInRect(&btnMicRect_, pt)) {
                    micEnabled_.store(!micEnabled_.load());
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    return 0;
                }
                if (h264Supported_ && PtInRect(&btnCodecRect_, pt)) {
                    useH264_.store(!useH264_.load());
                    applyQualityPreset(qualityPreset_);
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    return 0;
                }
                if (PtInRect(&btnGameMouseRect_, pt)) {
                    toggleGameMouseMode(true);
                    return 0;
                }
                if (PtInRect(&btnQualityRect_, pt)) {
                    applyQualityPreset((qualityPreset_ + 1) % 3);
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    return 0;
                }
                if (PtInRect(&btnTaskMgrRect_, pt)) {
                    sendRemoteTaskMgr();
                    return 0;
                }
                if (PtInRect(&btnFullscreenRect_, pt)) {
                    toggleFullscreen();
                    return 0;
                }
                if (PtInRect(&btnDesktopsRect_, pt)) {
                    vdm_.openTaskView();
                    return 0;
                }
                if (PtInRect(&btnPinRect_, pt)) {
                    hudPinned_ = !hudPinned_;
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    return 0;
                }
                if (PtInRect(&btnDisconnectRect_, pt)) {
                    PostMessageW(hwnd_, WM_CLOSE, 0, 0);
                    return 0;
                }
                return 0;
            }

            uint8_t btn = 0;
            bool down = false;
            if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP) {
                btn = 0;
                down = (msg == WM_LBUTTONDOWN);
            } else if (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP) {
                btn = 1;
                down = (msg == WM_RBUTTONDOWN);
            } else {
                btn = 2;
                down = (msg == WM_MBUTTONDOWN);
            }

            uint16_t nx = 0, ny = 0;
            if (mapClientToNorm(x, y, nx, ny)) {
                MouseButtonPayload pkt{btn, static_cast<uint8_t>(down ? 1 : 0), nx, ny};
                sock_.sendPacket(PacketType::MouseButton, &pkt, sizeof(pkt));
            }
            return 0;
        }

        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL: {
            MouseWheelPayload pkt{};
            pkt.delta = GET_WHEEL_DELTA_WPARAM(wParam);
            pkt.horizontal = (msg == WM_MOUSEHWHEEL) ? 1 : 0;
            sock_.sendPacket(PacketType::MouseWheel, &pkt, sizeof(pkt));
            return 0;
        }

        case WM_CLOSE:
            DestroyWindow(hwnd_);
            return 0;

        case WM_DESTROY:
            toggleGameMouseMode(false);
            RemoveClipboardFormatListener(hwnd_);
            KillTimer(hwnd_, kTimerStatsId);
            running_.store(false);
            PostQuitMessage(0);
            return 0;

        default:
            return DefWindowProcW(hwnd_, msg, wParam, lParam);
    }
}

void ClientWindow::updateHudRects(int clientW) {
    const int extraMon = (monitorCount_ > 1) ? 84 : 0;
    const int extraH264 = h264Supported_ ? 76 : 0;
    const int hudW = std::min(clientW, 1020 + extraMon + extraH264);
    const int hudH = 34;
    const int left = std::max(0, (clientW - hudW) / 2);
    hudRect_ = {left, 0, left + hudW, hudH};

    int rx = left + hudW - 8;
    btnDisconnectRect_ = {rx - 62, 5, rx, hudH - 5}; rx -= 67;
    btnPinRect_ = {rx - 40, 5, rx, hudH - 5}; rx -= 45;
    btnFullscreenRect_ = {rx - 60, 5, rx, hudH - 5}; rx -= 65;
    btnDesktopsRect_ = {rx - 104, 5, rx, hudH - 5}; rx -= 109;
    btnTaskMgrRect_ = {rx - 68, 5, rx, hudH - 5}; rx -= 73;
    btnGameMouseRect_ = {rx - 66, 5, rx, hudH - 5}; rx -= 71;
    btnQualityRect_ = {rx - 74, 5, rx, hudH - 5}; rx -= 79;
    if (h264Supported_) {
        btnCodecRect_ = {rx - 64, 5, rx, hudH - 5}; rx -= 69;
    } else {
        btnCodecRect_ = {0, 0, 0, 0};
    }
    btnMicRect_ = {rx - 64, 5, rx, hudH - 5}; rx -= 69;
    btnAudioRect_ = {rx - 64, 5, rx, hudH - 5}; rx -= 69;
    if (monitorCount_ > 1) {
        btnMonitorRect_ = {rx - 74, 5, rx, hudH - 5};
    } else {
        btnMonitorRect_ = {0, 0, 0, 0};
    }
}

D2D1_RECT_F ClientWindow::computeImageRect(float clientW, float clientH) const {
    if (remoteWidth_ == 0 || remoteHeight_ == 0 || clientW <= 0.0f || clientH <= 0.0f) {
        return D2D1::RectF(0.0f, 0.0f, clientW, clientH);
    }

    float scaleX = clientW / static_cast<float>(remoteWidth_);
    float scaleY = clientH / static_cast<float>(remoteHeight_);
    float scale = std::min(scaleX, scaleY);

    float drawW = static_cast<float>(remoteWidth_) * scale;
    float drawH = static_cast<float>(remoteHeight_) * scale;
    float offsetX = (clientW - drawW) * 0.5f;
    float offsetY = (clientH - drawH) * 0.5f;
    return D2D1::RectF(offsetX, offsetY, offsetX + drawW, offsetY + drawH);
}

bool ClientWindow::mapClientToNorm(int x, int y, uint16_t& outNormX, uint16_t& outNormY) const {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    D2D1_RECT_F imgRc = computeImageRect(static_cast<float>(rc.right - rc.left),
                                         static_cast<float>(rc.bottom - rc.top));
    int imgW = static_cast<int>(imgRc.right - imgRc.left);
    int imgH = static_cast<int>(imgRc.bottom - imgRc.top);
    if (imgW <= 0 || imgH <= 0) return false;

    int relX = std::clamp<int>(x - static_cast<int>(imgRc.left), 0, imgW - 1);
    int relY = std::clamp<int>(y - static_cast<int>(imgRc.top), 0, imgH - 1);

    outNormX = static_cast<uint16_t>((static_cast<uint32_t>(relX) * 65535U) / static_cast<uint32_t>(std::max(1, imgW - 1)));
    outNormY = static_cast<uint16_t>((static_cast<uint32_t>(relY) * 65535U) / static_cast<uint32_t>(std::max(1, imgH - 1)));
    return true;
}

void ClientWindow::onRender() {
    if (!ensureD2DResources()) return;

    // Upload latest decoded frame (or dirty sub-rect) to GPU bitmap
    {
        std::lock_guard<std::mutex> lock(frameMutex_);
        const bool needCreate = (!frameBitmap_ || bitmapW_ != frameW_ || bitmapH_ != frameH_);
        if ((frameDirty_ || needCreate) && !frameBgra_.empty() && frameW_ > 0 && frameH_ > 0) {
            if (needCreate) {
                frameBitmap_.Reset();
                D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE)
                );
                if (SUCCEEDED(renderTarget_->CreateBitmap(
                        D2D1::SizeU(frameW_, frameH_),
                        frameBgra_.data(),
                        static_cast<UINT32>(frameW_) * 4,
                        props,
                        &frameBitmap_))) {
                    bitmapW_ = frameW_;
                    bitmapH_ = frameH_;
                }
            } else if (fullDirty_ || dirtyBox_.right <= dirtyBox_.left || dirtyBox_.bottom <= dirtyBox_.top) {
                D2D1_RECT_U dest = D2D1::RectU(0, 0, frameW_, frameH_);
                frameBitmap_->CopyFromMemory(&dest, frameBgra_.data(), static_cast<UINT32>(frameW_) * 4);
            } else {
                const uint8_t* ptr = frameBgra_.data() +
                    (static_cast<size_t>(dirtyBox_.top) * frameW_ + dirtyBox_.left) * 4;
                frameBitmap_->CopyFromMemory(&dirtyBox_, ptr, static_cast<UINT32>(frameW_) * 4);
            }
            frameDirty_ = false;
            fullDirty_ = false;
            dirtyBox_ = D2D1::RectU(0, 0, 0, 0);
        }
    }

    D2D1_SIZE_F rtSize = renderTarget_->GetSize();
    renderTarget_->BeginDraw();
    renderTarget_->Clear(D2D1::ColorF(0.04f, 0.05f, 0.07f));

    if (frameBitmap_) {
        D2D1_RECT_F imgRc = computeImageRect(rtSize.width, rtSize.height);
        renderTarget_->DrawBitmap(frameBitmap_.Get(), imgRc, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    } else if (waitTextFormat_ && brTxt_) {
        std::wstring msg = L"Connexion à " + remoteNameWide_ + L" établie. En attente de l'image...";
        renderTarget_->DrawTextW(msg.c_str(), static_cast<UINT32>(msg.size()), waitTextFormat_.Get(),
                                 D2D1::RectF(0, 0, rtSize.width, rtSize.height), brTxt_.Get());
    }

    if (hudVisible_ && hudTextFormat_ && brHudBg_ && brTxt_) {
        auto* hudBgBr = brHudBg_.Get();
        auto* hudBorderBr = brHudBorder_.Get();
        auto* btnBr = brBtn_.Get();
        auto* accentBr = brAccent_.Get();
        auto* redBr = brRed_.Get();
        auto* txtBr = brTxt_.Get();

        D2D1_ROUNDED_RECT pill = D2D1::RoundedRect(
            D2D1::RectF(static_cast<float>(hudRect_.left), -8.0f,
                        static_cast<float>(hudRect_.right), static_cast<float>(hudRect_.bottom)),
            10.0f, 10.0f
        );
        renderTarget_->FillRoundedRectangle(pill, hudBgBr);
        renderTarget_->DrawRoundedRectangle(pill, hudBorderBr, 1.0f);

        float mbps = static_cast<float>(kbps_.load()) / 1000.0f;
        wchar_t mbpsBuf[16]{};
        swprintf_s(mbpsBuf, L"%.1f", mbps);
        std::wstring info = remoteNameWide_ + L"  •  " +
                            std::to_wstring(fps_.load()) + L" FPS  •  " +
                            std::to_wstring(rttMs_.load()) + L" ms  •  " +
                            mbpsBuf + L" Mbps";

        float infoRight = static_cast<float>(
            (monitorCount_ > 1 ? btnMonitorRect_.left : btnAudioRect_.left) - 6
        );
        renderTarget_->DrawTextW(info.c_str(), static_cast<UINT32>(info.size()), hudTextFormat_.Get(),
                                 D2D1::RectF(static_cast<float>(hudRect_.left + 10), 0.0f,
                                             infoRight, static_cast<float>(hudRect_.bottom)),
                                 txtBr);

        if (monitorCount_ > 1) {
            renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(toD2DRect(btnMonitorRect_), 6, 6), btnBr);
            std::wstring monTxt = L"Écran " + std::to_wstring(currentMonitor_ + 1) + L"/" + std::to_wstring(monitorCount_);
            renderTarget_->DrawTextW(monTxt.c_str(), static_cast<UINT32>(monTxt.size()),
                                     hudTextFormat_.Get(), toD2DRect(btnMonitorRect_), txtBr);
        }

        const bool muted = audioMuted_.load();
        renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(toD2DRect(btnAudioRect_), 6, 6),
                                            muted ? btnBr : accentBr);
        const wchar_t* audioLabel = muted ? L"Son: OFF" : L"Son: ON";
        renderTarget_->DrawTextW(audioLabel, static_cast<UINT32>(wcslen(audioLabel)),
                                 hudTextFormat_.Get(), toD2DRect(btnAudioRect_), txtBr);

        const bool micOn = micEnabled_.load();
        renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(toD2DRect(btnMicRect_), 6, 6),
                                            micOn ? accentBr : btnBr);
        const wchar_t* micLabel = micOn ? L"Mic: ON" : L"Mic: OFF";
        renderTarget_->DrawTextW(micLabel, static_cast<UINT32>(wcslen(micLabel)),
                                 hudTextFormat_.Get(), toD2DRect(btnMicRect_), txtBr);

        if (h264Supported_) {
            const bool h264 = useH264_.load();
            renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(toD2DRect(btnCodecRect_), 6, 6),
                                                h264 ? accentBr : btnBr);
            const wchar_t* codecLabel = h264 ? L"H.264" : L"JPEG";
            renderTarget_->DrawTextW(codecLabel, static_cast<UINT32>(wcslen(codecLabel)),
                                     hudTextFormat_.Get(), toD2DRect(btnCodecRect_), txtBr);
        }

        renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(toD2DRect(btnGameMouseRect_), 6, 6),
                                            gameMouseMode_ ? accentBr : btnBr);
        renderTarget_->DrawTextW(L"Jeu (F8)", 8, hudTextFormat_.Get(),
                                 toD2DRect(btnGameMouseRect_), txtBr);

        const wchar_t* qualLabel = (qualityPreset_ == 0) ? L"Rapide"
                                 : (qualityPreset_ == 1) ? L"Équilibré"
                                                         : L"Ultra";
        renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(toD2DRect(btnQualityRect_), 6, 6), btnBr);
        renderTarget_->DrawTextW(qualLabel, static_cast<UINT32>(wcslen(qualLabel)),
                                 hudTextFormat_.Get(), toD2DRect(btnQualityRect_), txtBr);

        renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(toD2DRect(btnTaskMgrRect_), 6, 6), btnBr);
        renderTarget_->DrawTextW(L"TaskMgr", 7, hudTextFormat_.Get(),
                                 toD2DRect(btnTaskMgrRect_), txtBr);

        renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(toD2DRect(btnDesktopsRect_), 6, 6), btnBr);
        renderTarget_->DrawTextW(L"Bureaux (Win+Tab)", 17, hudTextFormat_.Get(),
                                 toD2DRect(btnDesktopsRect_), txtBr);

        renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(toD2DRect(btnFullscreenRect_), 6, 6), btnBr);
        renderTarget_->DrawTextW(isFullscreen_ ? L"Fenêtre" : L"Plein", isFullscreen_ ? 7 : 5,
                                 hudTextFormat_.Get(), toD2DRect(btnFullscreenRect_), txtBr);

        renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(toD2DRect(btnPinRect_), 6, 6),
                                            hudPinned_ ? accentBr : btnBr);
        renderTarget_->DrawTextW(hudPinned_ ? L"Fixé" : L"Auto", 4, hudTextFormat_.Get(),
                                 toD2DRect(btnPinRect_), txtBr);

        renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(toD2DRect(btnDisconnectRect_), 6, 6), redBr);
        renderTarget_->DrawTextW(L"Quitter", 7, hudTextFormat_.Get(),
                                 toD2DRect(btnDisconnectRect_), txtBr);
    }

    HRESULT hr = renderTarget_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        releaseD2DResources();
    }
}

void ClientWindow::receiverLoop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ImageCodec codec;
    codec.init();
    H264Decoder h264Dec;
    uint16_t h264W = 0, h264H = 0;
    AudioPlayer audioPlayer;
    bool audioReady = audioPlayer.init();

    PacketType type{};
    std::vector<uint8_t> payload;
    std::vector<uint8_t> decodedBgra;

    while (running_.load()) {
        if (!sock_.recvPacket(type, payload)) {
            if (running_.load() && hwnd_) {
                PostMessageW(hwnd_, WM_APP_DISCONNECTED, 0, 0);
            }
            break;
        }

        if (type == PacketType::Frame && payload.size() > sizeof(FramePayloadHeader)) {
            FramePayloadHeader hdr{};
            std::memcpy(&hdr, payload.data(), sizeof(hdr));
            const uint8_t* jpegPtr = payload.data() + sizeof(hdr);
            const size_t jpegLen = payload.size() - sizeof(hdr);
            bytesCounter_.fetch_add(payload.size());

            uint16_t w = 0, h = 0;
            if (codec.decodeJpeg(jpegPtr, jpegLen, w, h, decodedBgra)) {
                {
                    std::lock_guard<std::mutex> lock(frameMutex_);
                    frameW_ = w;
                    frameH_ = h;
                    remoteWidth_ = w;
                    remoteHeight_ = h;
                    frameBgra_.swap(decodedBgra);
                    frameDirty_ = true;
                    fullDirty_ = true;
                }
                frameCounter_.fetch_add(1);
                if (hwnd_ && !renderPending_.exchange(true)) {
                    PostMessageW(hwnd_, WM_APP_FRAME_READY, 0, 0);
                }
            }
        } else if (type == PacketType::FrameRect && payload.size() > sizeof(FrameRectPayloadHeader)) {
            FrameRectPayloadHeader hdr{};
            std::memcpy(&hdr, payload.data(), sizeof(hdr));
            const uint8_t* jpegPtr = payload.data() + sizeof(hdr);
            const size_t jpegLen = payload.size() - sizeof(hdr);
            bytesCounter_.fetch_add(payload.size());

            uint16_t w = 0, h = 0;
            if (codec.decodeJpeg(jpegPtr, jpegLen, w, h, decodedBgra)) {
                {
                    std::lock_guard<std::mutex> lock(frameMutex_);
                    if (frameW_ == hdr.fullWidth && frameH_ == hdr.fullHeight &&
                        frameBgra_.size() == static_cast<size_t>(frameW_) * frameH_ * 4 &&
                        hdr.x + w <= frameW_ && hdr.y + h <= frameH_) {
                        const size_t rowBytes = static_cast<size_t>(w) * 4;
                        for (uint16_t y = 0; y < h; ++y) {
                            size_t dstOff = (static_cast<size_t>(hdr.y + y) * frameW_ + hdr.x) * 4;
                            std::memcpy(frameBgra_.data() + dstOff, decodedBgra.data() + static_cast<size_t>(y) * rowBytes, rowBytes);
                        }
                        if (!frameDirty_ || dirtyBox_.right <= dirtyBox_.left) {
                            dirtyBox_ = D2D1::RectU(hdr.x, hdr.y, hdr.x + w, hdr.y + h);
                        } else {
                            dirtyBox_.left = std::min<UINT32>(dirtyBox_.left, hdr.x);
                            dirtyBox_.top = std::min<UINT32>(dirtyBox_.top, hdr.y);
                            dirtyBox_.right = std::max<UINT32>(dirtyBox_.right, hdr.x + w);
                            dirtyBox_.bottom = std::max<UINT32>(dirtyBox_.bottom, hdr.y + h);
                        }
                        frameDirty_ = true;
                    }
                }
                frameCounter_.fetch_add(1);
                if (hwnd_ && !renderPending_.exchange(true)) {
                    PostMessageW(hwnd_, WM_APP_FRAME_READY, 0, 0);
                }
            }
        } else if (type == PacketType::Pong && payload.size() >= sizeof(PingPayload)) {
            PingPayload ping{};
            std::memcpy(&ping, payload.data(), sizeof(ping));
            uint64_t rtt = nowMs() - ping.timestampMs;
            rttMs_.store(static_cast<int>(rtt));
        } else if (type == PacketType::H264Frame && payload.size() > sizeof(FramePayloadHeader)) {
            FramePayloadHeader hdr{};
            std::memcpy(&hdr, payload.data(), sizeof(hdr));
            const uint8_t* h264Ptr = payload.data() + sizeof(hdr);
            const size_t h264Len = payload.size() - sizeof(hdr);
            bytesCounter_.fetch_add(payload.size());

            if (!h264Dec.isReady() || h264W != hdr.width || h264H != hdr.height) {
                if (h264Dec.init(hdr.width, hdr.height)) {
                    h264W = hdr.width;
                    h264H = hdr.height;
                }
            }
            uint16_t w = 0, h = 0;
            if (h264Dec.isReady() && h264Dec.decode(h264Ptr, h264Len, w, h, decodedBgra)) {
                {
                    std::lock_guard<std::mutex> lock(frameMutex_);
                    frameW_ = w;
                    frameH_ = h;
                    remoteWidth_ = w;
                    remoteHeight_ = h;
                    frameBgra_.swap(decodedBgra);
                    frameDirty_ = true;
                    fullDirty_ = true;
                }
                frameCounter_.fetch_add(1);
                if (hwnd_ && !renderPending_.exchange(true)) {
                    PostMessageW(hwnd_, WM_APP_FRAME_READY, 0, 0);
                }
            }
        } else if (type == PacketType::AudioFrame && payload.size() > sizeof(AudioFrameHeader)) {
            AudioFrameHeader hdr{};
            std::memcpy(&hdr, payload.data(), sizeof(hdr));
            bytesCounter_.fetch_add(payload.size());
            if (!audioReady || audioPlayer.sampleRate() != hdr.sampleRate) {
                audioReady = audioPlayer.init(hdr.sampleRate);
            }
            if (audioReady && !audioMuted_.load()) {
                const uint8_t* pcmPtr = payload.data() + sizeof(AudioFrameHeader);
                const size_t pcmLen = payload.size() - sizeof(AudioFrameHeader);
                audioPlayer.writePcm(pcmPtr, pcmLen);
            }
        } else if (type == PacketType::GamepadRumble && payload.size() >= sizeof(GamepadRumblePayload)) {
            GamepadRumblePayload r{};
            std::memcpy(&r, payload.data(), sizeof(r));
            if (r.index == 0) {
                rumbleLeft_.store(r.leftMotor);
                rumbleRight_.store(r.rightMotor);
            }
        } else if (type == PacketType::ClipboardText && !payload.empty()) {
            auto* txt = new std::string(reinterpret_cast<const char*>(payload.data()), payload.size());
            if (hwnd_) {
                PostMessageW(hwnd_, WM_APP_CLIPBOARD_IN, 0, reinterpret_cast<LPARAM>(txt));
            } else {
                delete txt;
            }
        }
    }

    h264Dec.shutdown();
    audioPlayer.stop();
    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }
}

void ClientWindow::pingLoop() {
    while (running_.load()) {
        PingPayload p{nowMs()};
        sock_.sendPacket(PacketType::Ping, &p, sizeof(p));
        for (int i = 0; i < 10 && running_.load(); ++i) {
            Sleep(100);
        }
    }
}

void ClientWindow::gamepadLoop() {
    GamepadReader reader;
    if (!reader.init()) return;

    GamepadStatePayload prev[4]{};
    bool hasPrev[4]{};
    uint16_t lastL = 0, lastR = 0;

    while (running_.load()) {
        uint16_t rl = rumbleLeft_.load();
        uint16_t rr = rumbleRight_.load();
        if (rl != lastL || rr != lastR) {
            reader.setRumble(0, rl, rr);
            lastL = rl;
            lastR = rr;
        }
        for (uint8_t idx = 0; idx < 4; ++idx) {
            GamepadStatePayload st{};
            if (reader.poll(idx, st)) {
                if (!hasPrev[idx] || std::memcmp(&prev[idx], &st, sizeof(st)) != 0) {
                    prev[idx] = st;
                    hasPrev[idx] = true;
                    sock_.sendPacket(PacketType::GamepadState, &st, sizeof(st));
                }
            } else if (hasPrev[idx]) {
                GamepadStatePayload zero{};
                zero.index = idx;
                hasPrev[idx] = false;
                sock_.sendPacket(PacketType::GamepadState, &zero, sizeof(zero));
            }
        }
        Sleep(8);
    }
}

void ClientWindow::micLoop() {
    HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    AudioCapture mic;
    bool initialized = false;
    std::vector<uint8_t> pcm;
    std::vector<uint8_t> pktBuf;

    while (running_.load()) {
        if (micEnabled_.load()) {
            if (!initialized) {
                initialized = mic.init(false);
            }
            if (initialized && mic.readPcm(pcm) && !pcm.empty()) {
                AudioFrameHeader hdr{};
                hdr.sampleRate = kAudioSampleRate;
                hdr.channels = kAudioChannels;
                hdr.bitsPerSample = kAudioBitsPerSample;

                pktBuf.resize(sizeof(hdr) + pcm.size());
                std::memcpy(pktBuf.data(), &hdr, sizeof(hdr));
                std::memcpy(pktBuf.data() + sizeof(hdr), pcm.data(), pcm.size());
                sock_.sendPacket(PacketType::MicAudioFrame, pktBuf.data(), static_cast<uint32_t>(pktBuf.size()));
            }
            Sleep(8);
        } else {
            if (initialized) {
                mic.stop();
                initialized = false;
            }
            Sleep(50);
        }
    }

    mic.stop();
    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }
}

void ClientWindow::sendDroppedFiles(HDROP hDrop) {
    UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
    std::vector<std::wstring> files;
    for (UINT i = 0; i < count; ++i) {
        UINT len = DragQueryFileW(hDrop, i, nullptr, 0);
        if (len > 0) {
            std::wstring path(len, L'\0');
            DragQueryFileW(hDrop, i, path.data(), len + 1);
            files.push_back(std::move(path));
        }
    }

    uint32_t baseId = nextTransferId_;
    nextTransferId_ += static_cast<uint32_t>(files.size());

    std::thread([this, files = std::move(files), baseId]() {
        constexpr size_t kChunkSize = 256 * 1024;
        std::vector<uint8_t> buf(sizeof(FileChunkPayloadHeader) + kChunkSize);

        for (size_t i = 0; i < files.size() && running_.load(); ++i) {
            std::filesystem::path p(files[i]);
            std::error_code ec;
            if (!std::filesystem::is_regular_file(p, ec)) continue;

            uint64_t totalSize = std::filesystem::file_size(p, ec);
            std::ifstream in(p, std::ios::binary);
            if (!in.is_open()) continue;

            uint32_t tid = baseId + static_cast<uint32_t>(i);
            std::string nameUtf8;
            {
                std::wstring fn = p.filename().wstring();
                int ulen = WideCharToMultiByte(CP_UTF8, 0, fn.c_str(), -1, nullptr, 0, nullptr, nullptr);
                if (ulen > 1) {
                    nameUtf8.resize(static_cast<size_t>(ulen - 1));
                    WideCharToMultiByte(CP_UTF8, 0, fn.c_str(), -1, nameUtf8.data(), ulen, nullptr, nullptr);
                }
            }

            FileBeginPayload begin{};
            begin.transferId = tid;
            begin.totalSize = totalSize;
            strncpy_s(begin.fileName, nameUtf8.c_str(), _TRUNCATE);
            if (!sock_.sendPacket(PacketType::FileBegin, &begin, sizeof(begin))) break;

            FileChunkPayloadHeader chHdr{tid};
            std::memcpy(buf.data(), &chHdr, sizeof(chHdr));

            while (running_.load() && in) {
                in.read(reinterpret_cast<char*>(buf.data() + sizeof(chHdr)), kChunkSize);
                std::streamsize n = in.gcount();
                if (n > 0) {
                    if (!sock_.sendPacket(PacketType::FileChunk, buf.data(),
                                          static_cast<uint32_t>(sizeof(chHdr) + n))) {
                        break;
                    }
                }
            }

            FileEndPayload end{tid};
            sock_.sendPacket(PacketType::FileEnd, &end, sizeof(end));
        }
    }).detach();
}

} // namespace wave
