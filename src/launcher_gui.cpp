#include "launcher_gui.hpp"

#include "client_window.hpp"
#include "config.hpp"
#include "h264_codec.hpp"
#include "host_session.hpp"
#include "network.hpp"

#include <windows.h>
#include <shellapi.h>
#include <d2d1.h>
#include <dwrite.h>
#include <dwmapi.h>
#include <windowsx.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace wave {

namespace {
constexpr INT_PTR IDC_HOST_PORT = 101;
constexpr INT_PTR IDC_HOST_PIN = 102;
constexpr INT_PTR IDC_CLIENT_IP = 202;
constexpr INT_PTR IDC_CLIENT_PORT = 203;
constexpr INT_PTR IDC_CLIENT_PIN = 204;

constexpr UINT WM_APP_HOST_STATUS = WM_APP + 10;
constexpr UINT WM_APP_HOSTS_FOUND = WM_APP + 11;
constexpr UINT WM_APP_TRAY = WM_APP + 12;
constexpr UINT_PTR kTimerDiscoveryId = 2;

// Window dimensions: 780 x 496 (2-column desktop proportions)
constexpr int kWinW = 780;
constexpr int kWinH = 496;

enum class HoverZone {
    None,
    MinBtn,
    CloseBtn,
    HostBtn,
    GpuBtn,
    RefreshBtn,
    ToggleVDesktop,
    Qual0,
    Qual1,
    Qual2,
    ConnectBtn,
    Row0,
    Row1,
    Row2,
    Row3
};

std::string toUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string out(len > 0 ? len - 1 : 0, '\0');
    if (len > 1) {
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, out.data(), len, nullptr, nullptr);
    }
    return out;
}

std::wstring toWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring out(len > 0 ? len - 1 : 0, '\0');
    if (len > 1) {
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), len);
    }
    return out;
}

std::wstring getControlText(HWND ctrl) {
    int len = GetWindowTextLengthW(ctrl);
    std::wstring s(len, L'\0');
    if (len > 0) {
        GetWindowTextW(ctrl, s.data(), len + 1);
    }
    return s;
}

D2D1_RECT_F d2dRect(float l, float t, float r, float b) {
    return D2D1::RectF(l, t, r, b);
}

bool hitTest(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

struct LauncherState {
    HWND hwnd = nullptr;
    HFONT editFont = nullptr;
    HBRUSH editBrush = nullptr;

    HWND hostPortEdit = nullptr;
    HWND hostPinEdit = nullptr;
    HWND clientIpEdit = nullptr;
    HWND clientPortEdit = nullptr;
    HWND clientPinEdit = nullptr;

    Microsoft::WRL::ComPtr<ID2D1Factory> d2dFactory;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwriteFactory;
    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> rt;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtBrand;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtSection;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtBody;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtMono;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtSmall;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtBtn;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtCenter;

    HostSession hostSession;
    std::wstring hostStatusText = L"Hors ligne";
    std::wstring scanStatusText = L"Recherche de PC sur le réseau local...";
    std::wstring localIpText;
    std::wstring localNameText;
    std::vector<DiscoveredHost> discoveredHosts;
    std::atomic<bool> scanning{false};

    int selectedHostIdx = -1;
    HoverZone hoverZone = HoverZone::None;
    bool useVirtualDesktop = true;
    int qualityPreset = 1; // 0=Rapide, 1=Equilibre, 2=Ultra
    int hostGpuIndex = 0;
    std::vector<std::wstring> gpuEncoders;
    bool trackingMouse = false;
    bool trayActive = false;
    NOTIFYICONDATAW nid{};

    // Top bar controls
    D2D1_RECT_F rcMinBtn = d2dRect(704, 8, 736, 34);
    D2D1_RECT_F rcCloseBtn = d2dRect(740, 8, 772, 34);

    // Left Sidebar (x = 0..256, y = 44..496): Host ("Ce PC")
    D2D1_RECT_F rcBoxHostPort = d2dRect(24, 212, 116, 244);
    D2D1_RECT_F rcBoxHostPin = d2dRect(132, 212, 232, 244);
    D2D1_RECT_F rcGpuBtn = d2dRect(24, 276, 232, 308);
    D2D1_RECT_F rcHostBtn = d2dRect(24, 432, 232, 470);

    // Right Workspace (x = 256..780, y = 44..496): Client
    D2D1_RECT_F rcRefreshBtn = d2dRect(664, 62, 756, 90);
    D2D1_RECT_F rcTable = d2dRect(280, 102, 756, 266);

    D2D1_RECT_F rcBoxClientIp = d2dRect(280, 302, 504, 334);
    D2D1_RECT_F rcBoxClientPort = d2dRect(520, 302, 616, 334);
    D2D1_RECT_F rcBoxClientPin = d2dRect(632, 302, 756, 334);

    D2D1_RECT_F rcVDesktopToggle = d2dRect(280, 356, 530, 384);
    D2D1_RECT_F rcQualSeg[3] = {
        d2dRect(556, 355, 620, 385),
        d2dRect(620, 355, 692, 385),
        d2dRect(692, 355, 756, 385)
    };
    D2D1_RECT_F rcConnectBtn = d2dRect(280, 428, 756, 470);
};

HoverZone computeHoverZone(const LauncherState* st, float x, float y) {
    if (hitTest(st->rcMinBtn, x, y)) return HoverZone::MinBtn;
    if (hitTest(st->rcCloseBtn, x, y)) return HoverZone::CloseBtn;
    if (hitTest(st->rcHostBtn, x, y)) return HoverZone::HostBtn;
    if (hitTest(st->rcGpuBtn, x, y)) return HoverZone::GpuBtn;
    if (hitTest(st->rcRefreshBtn, x, y)) return HoverZone::RefreshBtn;
    if (hitTest(st->rcVDesktopToggle, x, y)) return HoverZone::ToggleVDesktop;
    if (hitTest(st->rcQualSeg[0], x, y)) return HoverZone::Qual0;
    if (hitTest(st->rcQualSeg[1], x, y)) return HoverZone::Qual1;
    if (hitTest(st->rcQualSeg[2], x, y)) return HoverZone::Qual2;
    if (hitTest(st->rcConnectBtn, x, y)) return HoverZone::ConnectBtn;

    if (!st->discoveredHosts.empty() && x >= st->rcTable.left && x <= st->rcTable.right) {
        float relY = y - (st->rcTable.top + 32.0f);
        if (relY >= 0.0f) {
            int idx = static_cast<int>(relY / 32.0f);
            if (idx == 0 && st->discoveredHosts.size() > 0) return HoverZone::Row0;
            if (idx == 1 && st->discoveredHosts.size() > 1) return HoverZone::Row1;
            if (idx == 2 && st->discoveredHosts.size() > 2) return HoverZone::Row2;
            if (idx == 3 && st->discoveredHosts.size() > 3) return HoverZone::Row3;
        }
    }
    return HoverZone::None;
}

bool ensureD2D(LauncherState* st) {
    if (!st->d2dFactory) {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, st->d2dFactory.GetAddressOf()))) {
            return false;
        }
    }
    if (!st->dwriteFactory) {
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(st->dwriteFactory.GetAddressOf())))) {
            return false;
        }
        auto makeFmt = [&](const wchar_t* family, float size, DWRITE_FONT_WEIGHT w, IDWriteTextFormat** out,
                           DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING) {
            st->dwriteFactory->CreateTextFormat(family, nullptr, w,
                                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                size, L"fr-FR", out);
            if (*out) {
                (*out)->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                (*out)->SetTextAlignment(align);
                (*out)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                Microsoft::WRL::ComPtr<IDWriteInlineObject> ellipsis;
                if (SUCCEEDED(st->dwriteFactory->CreateEllipsisTrimmingSign(*out, &ellipsis))) {
                    (*out)->SetTrimming(&trimming, ellipsis.Get());
                }
            }
        };
        makeFmt(L"Segoe UI", 14.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &st->fmtBrand);
        makeFmt(L"Segoe UI", 15.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &st->fmtSection);
        makeFmt(L"Segoe UI", 13.0f, DWRITE_FONT_WEIGHT_NORMAL, &st->fmtBody);
        makeFmt(L"Consolas", 12.5f, DWRITE_FONT_WEIGHT_NORMAL, &st->fmtMono);
        makeFmt(L"Segoe UI", 12.0f, DWRITE_FONT_WEIGHT_NORMAL, &st->fmtSmall);
        makeFmt(L"Segoe UI", 13.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &st->fmtBtn, DWRITE_TEXT_ALIGNMENT_CENTER);
        makeFmt(L"Segoe UI", 12.0f, DWRITE_FONT_WEIGHT_MEDIUM, &st->fmtCenter, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    if (!st->rt && st->hwnd) {
        RECT rc{};
        GetClientRect(st->hwnd, &rc);
        D2D1_SIZE_U size = D2D1::SizeU(
            static_cast<UINT32>(std::max<LONG>(1, rc.right - rc.left)),
            static_cast<UINT32>(std::max<LONG>(1, rc.bottom - rc.top))
        );
        D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties();
        rtProps.dpiX = 96.0f;
        rtProps.dpiY = 96.0f;
        D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps = D2D1::HwndRenderTargetProperties(st->hwnd, size);
        if (FAILED(st->d2dFactory->CreateHwndRenderTarget(rtProps, hwndProps, &st->rt))) {
            return false;
        }
    }
    return st->rt != nullptr;
}

void startAsyncDiscovery(LauncherState* st) {
    if (!st || st->scanning.exchange(true)) return;
    st->scanStatusText = L"Recherche de PC sur le réseau local...";
    InvalidateRect(st->hwnd, nullptr, FALSE);

    HWND hwnd = st->hwnd;
    std::thread([hwnd]() {
        auto hosts = discoverLanHosts(650);
        auto* ptr = new std::vector<DiscoveredHost>(std::move(hosts));
        PostMessageW(hwnd, WM_APP_HOSTS_FOUND, 0, reinterpret_cast<LPARAM>(ptr));
    }).detach();
}

void saveCurrentConfig(LauncherState* st) {
    if (!st) return;
    AppConfig cfg;
    int hp = _wtoi(getControlText(st->hostPortEdit).c_str());
    cfg.hostPort = (hp > 0 && hp <= 65535) ? static_cast<uint16_t>(hp) : kDefaultPort;
    cfg.hostPin = toUtf8(getControlText(st->hostPinEdit));
    cfg.lastIp = toUtf8(getControlText(st->clientIpEdit));
    int cp = _wtoi(getControlText(st->clientPortEdit).c_str());
    cfg.clientPort = (cp > 0 && cp <= 65535) ? static_cast<uint16_t>(cp) : kDefaultPort;
    cfg.clientPin = toUtf8(getControlText(st->clientPinEdit));
    cfg.useVirtualDesktop = st->useVirtualDesktop;
    cfg.qualityPreset = st->qualityPreset;
    cfg.hostGpuIndex = st->hostGpuIndex;
    saveAppConfig(cfg);
}

void addTrayIcon(LauncherState* st) {
    if (!st || st->trayActive) return;
    st->nid = {};
    st->nid.cbSize = sizeof(NOTIFYICONDATAW);
    st->nid.hWnd = st->hwnd;
    st->nid.uID = 1;
    st->nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_INFO;
    st->nid.uCallbackMessage = WM_APP_TRAY;
    st->nid.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(100));
    wcscpy_s(st->nid.szTip, L"Wave — Serveur actif");
    wcscpy_s(st->nid.szInfoTitle, L"Wave");
    wcscpy_s(st->nid.szInfo, L"Le serveur reste actif en arrière-plan. Cliquez sur l'icône pour rouvrir.");
    st->nid.dwInfoFlags = NIIF_INFO;
    if (Shell_NotifyIconW(NIM_ADD, &st->nid)) {
        st->trayActive = true;
    }
}

void removeTrayIcon(LauncherState* st) {
    if (!st || !st->trayActive) return;
    Shell_NotifyIconW(NIM_DELETE, &st->nid);
    st->trayActive = false;
}

void connectNow(LauncherState* st) {
    if (!st) return;
    saveCurrentConfig(st);
    std::string ip = toUtf8(getControlText(st->clientIpEdit));
    int portInt = _wtoi(getControlText(st->clientPortEdit).c_str());
    uint16_t port = (portInt > 0 && portInt <= 65535) ? static_cast<uint16_t>(portInt) : kDefaultPort;
    std::string pin = toUtf8(getControlText(st->clientPinEdit));

    if (ip.empty()) {
        MessageBoxW(st->hwnd, L"Sélectionnez un PC détecté ou saisissez une adresse IP.", L"Wave", MB_OK | MB_ICONWARNING);
        return;
    }

    ShowWindow(st->hwnd, SW_HIDE);
    ClientWindow viewer;
    std::wstring err;
    if (!viewer.run(ip, port, pin, st->useVirtualDesktop, st->qualityPreset, err)) {
        MessageBoxW(st->hwnd, err.c_str(), L"Wave - Erreur de connexion", MB_OK | MB_ICONERROR);
    }
    ShowWindow(st->hwnd, SW_SHOW);
    SetForegroundWindow(st->hwnd);
}

void renderLauncher(LauncherState* st) {
    if (!st || !ensureD2D(st)) return;

    auto* rt = st->rt.Get();
    rt->BeginDraw();

    // Neutral graphite palette (quiet chrome, high-contrast primary action)
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brBg, brSidebar, brSurface, brInput,
        brBorder, brFocus, brText, brSec, brMuted, brPrimary, brPrimaryHover, brDarkText,
        brGreen, brRed, brRedHover, brBtn, brBtnHover, brAccent, brRowHover, brRowSel;

    rt->CreateSolidColorBrush(D2D1::ColorF(0x0E0E10), &brBg);
    rt->CreateSolidColorBrush(D2D1::ColorF(0x141417), &brSidebar);
    rt->CreateSolidColorBrush(D2D1::ColorF(0x18181B), &brSurface);
    rt->CreateSolidColorBrush(D2D1::ColorF(0x1E1E22), &brInput);
    rt->CreateSolidColorBrush(D2D1::ColorF(0x27272A), &brBorder);
    rt->CreateSolidColorBrush(D2D1::ColorF(0x3B82F6), &brFocus);
    rt->CreateSolidColorBrush(D2D1::ColorF(0xF4F4F5), &brText);
    rt->CreateSolidColorBrush(D2D1::ColorF(0xA1A1AA), &brSec);
    rt->CreateSolidColorBrush(D2D1::ColorF(0x71717A), &brMuted);
    rt->CreateSolidColorBrush(D2D1::ColorF(0xF4F4F5), &brPrimary);
    rt->CreateSolidColorBrush(D2D1::ColorF(0xE4E4E7), &brPrimaryHover);
    rt->CreateSolidColorBrush(D2D1::ColorF(0x09090B), &brDarkText);
    rt->CreateSolidColorBrush(D2D1::ColorF(0x22C55E), &brGreen);
    rt->CreateSolidColorBrush(D2D1::ColorF(0xDC2626), &brRed);
    rt->CreateSolidColorBrush(D2D1::ColorF(0xEF4444), &brRedHover);
    rt->CreateSolidColorBrush(D2D1::ColorF(0x27272A), &brBtn);
    rt->CreateSolidColorBrush(D2D1::ColorF(0x323236), &brBtnHover);
    rt->CreateSolidColorBrush(D2D1::ColorF(0x3B82F6), &brAccent);
    rt->CreateSolidColorBrush(D2D1::ColorF(0x1F1F24), &brRowHover);
    rt->CreateSolidColorBrush(D2D1::ColorF(0x23262F), &brRowSel);

    rt->Clear(D2D1::ColorF(0x0E0E10));

    // Left sidebar background
    rt->FillRectangle(d2dRect(0, 42, 256, static_cast<float>(kWinH)), brSidebar.Get());

    // Hairline dividers (top bar & sidebar)
    rt->DrawLine(D2D1::Point2F(0, 42), D2D1::Point2F(static_cast<float>(kWinW), 42), brBorder.Get(), 1.0f);
    rt->DrawLine(D2D1::Point2F(256, 42), D2D1::Point2F(256, static_cast<float>(kWinH)), brBorder.Get(), 1.0f);

    // Outer window hairline
    rt->DrawRoundedRectangle(D2D1::RoundedRect(d2dRect(0.5f, 0.5f, kWinW - 0.5f, kWinH - 0.5f), 8.0f, 8.0f),
                             brBorder.Get(), 1.0f);

    // Top bar (0..42)
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(24.0f, 21.0f), 4.0f, 4.0f),
                    st->hostSession.isRunning() ? brGreen.Get() : brAccent.Get());
    rt->DrawTextW(L"Wave", 4, st->fmtBrand.Get(), d2dRect(36, 0, 100, 42), brText.Get());
    rt->DrawTextW(L"Bureau distant & streaming LAN", 30, st->fmtSmall.Get(), d2dRect(84, 1, 360, 42), brMuted.Get());

    if (st->hoverZone == HoverZone::MinBtn) {
        rt->FillRoundedRectangle(D2D1::RoundedRect(st->rcMinBtn, 6.0f, 6.0f), brBtn.Get());
    }
    rt->DrawTextW(L"—", 1, st->fmtCenter.Get(), st->rcMinBtn, brSec.Get());

    if (st->hoverZone == HoverZone::CloseBtn) {
        rt->FillRoundedRectangle(D2D1::RoundedRect(st->rcCloseBtn, 6.0f, 6.0f), brRed.Get());
    }
    rt->DrawTextW(L"✕", 1, st->fmtCenter.Get(), st->rcCloseBtn,
                  st->hoverZone == HoverZone::CloseBtn ? brText.Get() : brSec.Get());

    // === LEFT SIDEBAR: Host ("Ce PC") ===
    bool hostRunning = st->hostSession.isRunning();
    rt->DrawTextW(L"Ce PC (Hôte)", 12, st->fmtSection.Get(), d2dRect(24, 62, 232, 88), brText.Get());

    // Host machine info box
    D2D1_ROUNDED_RECT infoCard = D2D1::RoundedRect(d2dRect(24, 102, 232, 174), 8.0f, 8.0f);
    rt->FillRoundedRectangle(infoCard, brSurface.Get());
    rt->DrawRoundedRectangle(infoCard, brBorder.Get(), 1.0f);

    rt->DrawTextW(st->localNameText.c_str(), static_cast<UINT32>(st->localNameText.size()), st->fmtBody.Get(),
                  d2dRect(36, 110, 220, 130), brText.Get());
    rt->DrawTextW(st->localIpText.c_str(), static_cast<UINT32>(st->localIpText.size()), st->fmtMono.Get(),
                  d2dRect(36, 130, 220, 148), brSec.Get());
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(41.0f, 159.0f), 3.5f, 3.5f),
                    hostRunning ? brGreen.Get() : brMuted.Get());
    rt->DrawTextW(st->hostStatusText.c_str(), static_cast<UINT32>(st->hostStatusText.size()), st->fmtSmall.Get(),
                  d2dRect(51, 149, 220, 169), hostRunning ? brText.Get() : brMuted.Get());

    auto drawInputBox = [&](const D2D1_RECT_F& r, HWND editHwnd) {
        bool focused = (GetFocus() == editHwnd);
        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, 7.0f, 7.0f);
        rt->FillRoundedRectangle(rr, brInput.Get());
        rt->DrawRoundedRectangle(rr, focused ? brFocus.Get() : brBorder.Get(), focused ? 1.5f : 1.0f);
    };

    rt->DrawTextW(L"Port", 4, st->fmtSmall.Get(), d2dRect(24, 190, 116, 208), brSec.Get());
    rt->DrawTextW(L"Code PIN", 8, st->fmtSmall.Get(), d2dRect(132, 190, 232, 208), brSec.Get());
    drawInputBox(st->rcBoxHostPort, st->hostPortEdit);
    drawInputBox(st->rcBoxHostPin, st->hostPinEdit);

    rt->DrawTextW(L"GPU d'encodage", 14, st->fmtSmall.Get(), d2dRect(24, 256, 232, 274), brSec.Get());
    bool hoverGpu = (st->hoverZone == HoverZone::GpuBtn);
    rt->FillRoundedRectangle(D2D1::RoundedRect(st->rcGpuBtn, 7.0f, 7.0f),
                             hoverGpu ? brBtnHover.Get() : brSurface.Get());
    rt->DrawRoundedRectangle(D2D1::RoundedRect(st->rcGpuBtn, 7.0f, 7.0f), brBorder.Get(), 1.0f);
    std::wstring gpuLabel = L"Auto";
    if (!st->gpuEncoders.empty() && st->hostGpuIndex < static_cast<int>(st->gpuEncoders.size())) {
        gpuLabel = st->gpuEncoders[st->hostGpuIndex];
    }
    rt->DrawTextW(gpuLabel.c_str(), static_cast<UINT32>(gpuLabel.size()), st->fmtSmall.Get(),
                  d2dRect(st->rcGpuBtn.left + 10, st->rcGpuBtn.top, st->rcGpuBtn.right - 22, st->rcGpuBtn.bottom),
                  brText.Get());
    rt->DrawTextW(L"▾", 1, st->fmtCenter.Get(),
                  d2dRect(st->rcGpuBtn.right - 22, st->rcGpuBtn.top, st->rcGpuBtn.right - 6, st->rcGpuBtn.bottom),
                  brMuted.Get());

    rt->DrawTextW(L"Astuce : réduisez avec — pour laisser le serveur actif en arrière-plan.",
                  69, st->fmtSmall.Get(), d2dRect(24, 326, 232, 366), brMuted.Get());

    // Host Start/Stop button
    bool hoverHostBtn = (st->hoverZone == HoverZone::HostBtn);
    auto* hostBg = hostRunning ? (hoverHostBtn ? brRedHover.Get() : brRed.Get())
                               : (hoverHostBtn ? brBtnHover.Get() : brBtn.Get());
    rt->FillRoundedRectangle(D2D1::RoundedRect(st->rcHostBtn, 8.0f, 8.0f), hostBg);
    if (!hostRunning) {
        rt->DrawRoundedRectangle(D2D1::RoundedRect(st->rcHostBtn, 8.0f, 8.0f), brBorder.Get(), 1.0f);
    }
    const wchar_t* hostBtnTxt = hostRunning ? L"Arrêter le serveur" : L"Partager ce PC";
    rt->DrawTextW(hostBtnTxt, static_cast<UINT32>(wcslen(hostBtnTxt)), st->fmtBtn.Get(), st->rcHostBtn, brText.Get());

    // === RIGHT WORKSPACE: Client ("Se connecter") ===
    rt->DrawTextW(L"Machines sur le réseau", 22, st->fmtSection.Get(), d2dRect(280, 62, 540, 88), brText.Get());

    bool hoverRefresh = (st->hoverZone == HoverZone::RefreshBtn);
    rt->FillRoundedRectangle(D2D1::RoundedRect(st->rcRefreshBtn, 7.0f, 7.0f),
                             hoverRefresh ? brBtnHover.Get() : brSurface.Get());
    rt->DrawRoundedRectangle(D2D1::RoundedRect(st->rcRefreshBtn, 7.0f, 7.0f), brBorder.Get(), 1.0f);
    rt->DrawTextW(L"Actualiser", 10, st->fmtCenter.Get(), st->rcRefreshBtn, brText.Get());

    // Discovered PCs table
    D2D1_ROUNDED_RECT tblRr = D2D1::RoundedRect(st->rcTable, 10.0f, 10.0f);
    rt->FillRoundedRectangle(tblRr, brSurface.Get());
    rt->DrawRoundedRectangle(tblRr, brBorder.Get(), 1.0f);

    float tblTop = st->rcTable.top;
    rt->DrawTextW(L"Nom", 3, st->fmtSmall.Get(), d2dRect(296, tblTop + 4, 460, tblTop + 28), brMuted.Get());
    rt->DrawTextW(L"Adresse IP", 10, st->fmtSmall.Get(), d2dRect(464, tblTop + 4, 600, tblTop + 28), brMuted.Get());
    rt->DrawTextW(L"Port", 4, st->fmtSmall.Get(), d2dRect(604, tblTop + 4, 662, tblTop + 28), brMuted.Get());
    rt->DrawTextW(L"Écran", 5, st->fmtSmall.Get(), d2dRect(666, tblTop + 4, 744, tblTop + 28), brMuted.Get());
    rt->DrawLine(D2D1::Point2F(st->rcTable.left + 1, tblTop + 30),
                 D2D1::Point2F(st->rcTable.right - 1, tblTop + 30), brBorder.Get(), 1.0f);

    if (st->discoveredHosts.empty()) {
        rt->DrawTextW(st->scanStatusText.c_str(), static_cast<UINT32>(st->scanStatusText.size()), st->fmtCenter.Get(),
                      d2dRect(st->rcTable.left + 16, tblTop + 34, st->rcTable.right - 16, st->rcTable.bottom - 8),
                      brMuted.Get());
    } else {
        const float rowH = 32.0f;
        const int maxRows = std::min<int>(4, static_cast<int>(st->discoveredHosts.size()));
        int hoverRow = (st->hoverZone == HoverZone::Row0) ? 0
                     : (st->hoverZone == HoverZone::Row1) ? 1
                     : (st->hoverZone == HoverZone::Row2) ? 2
                     : (st->hoverZone == HoverZone::Row3) ? 3 : -1;
        for (int i = 0; i < maxRows; ++i) {
            float ry = tblTop + 32.0f + i * rowH;
            D2D1_RECT_F rowRc = d2dRect(st->rcTable.left + 4, ry + 1, st->rcTable.right - 4, ry + rowH - 1);
            if (i == st->selectedHostIdx) {
                rt->FillRoundedRectangle(D2D1::RoundedRect(rowRc, 6.0f, 6.0f), brRowSel.Get());
                rt->FillRoundedRectangle(
                    D2D1::RoundedRect(d2dRect(rowRc.left + 2, rowRc.top + 6, rowRc.left + 5, rowRc.bottom - 6), 1.5f, 1.5f),
                    brAccent.Get()
                );
            } else if (i == hoverRow) {
                rt->FillRoundedRectangle(D2D1::RoundedRect(rowRc, 6.0f, 6.0f), brRowHover.Get());
            }

            const auto& h = st->discoveredHosts[i];
            std::wstring wName = toWide(h.name);
            std::wstring wIp = toWide(h.ip);
            std::wstring wPort = std::to_wstring(h.port);
            std::wstring wRes = (h.screenWidth && h.screenHeight)
                ? (std::to_wstring(h.screenWidth) + L"×" + std::to_wstring(h.screenHeight))
                : L"—";

            rt->DrawTextW(wName.c_str(), static_cast<UINT32>(wName.size()), st->fmtBody.Get(),
                          d2dRect(298, ry, 460, ry + rowH), brText.Get());
            rt->DrawTextW(wIp.c_str(), static_cast<UINT32>(wIp.size()), st->fmtMono.Get(),
                          d2dRect(464, ry, 600, ry + rowH), brSec.Get());
            rt->DrawTextW(wPort.c_str(), static_cast<UINT32>(wPort.size()), st->fmtMono.Get(),
                          d2dRect(604, ry, 662, ry + rowH), brMuted.Get());
            rt->DrawTextW(wRes.c_str(), static_cast<UINT32>(wRes.size()), st->fmtMono.Get(),
                          d2dRect(666, ry, 744, ry + rowH), brMuted.Get());
        }
    }

    // Connection inputs row
    rt->DrawTextW(L"Adresse IP distante", 19, st->fmtSmall.Get(), d2dRect(280, 280, 504, 298), brSec.Get());
    rt->DrawTextW(L"Port", 4, st->fmtSmall.Get(), d2dRect(520, 280, 616, 298), brSec.Get());
    rt->DrawTextW(L"Code PIN", 8, st->fmtSmall.Get(), d2dRect(632, 280, 756, 298), brSec.Get());

    drawInputBox(st->rcBoxClientIp, st->clientIpEdit);
    drawInputBox(st->rcBoxClientPort, st->clientPortEdit);
    drawInputBox(st->rcBoxClientPin, st->clientPinEdit);

    // Virtual desktop switch + Quality segmented control
    D2D1_RECT_F swTrack = d2dRect(280, 361, 314, 379);
    rt->FillRoundedRectangle(D2D1::RoundedRect(swTrack, 9.0f, 9.0f),
                             st->useVirtualDesktop ? brAccent.Get() : brBtn.Get());
    float knobX = st->useVirtualDesktop ? 305.0f : 289.0f;
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knobX, 370.0f), 6.5f, 6.5f), brText.Get());
    rt->DrawTextW(L"Bureau virtuel dédié (Win+Tab)", 30, st->fmtBody.Get(),
                  d2dRect(322, 356, 540, 384), brText.Get());

    D2D1_ROUNDED_RECT segOuter = D2D1::RoundedRect(d2dRect(556, 355, 756, 385), 8.0f, 8.0f);
    rt->FillRoundedRectangle(segOuter, brSurface.Get());
    rt->DrawRoundedRectangle(segOuter, brBorder.Get(), 1.0f);
    const wchar_t* segLabels[3] = {L"Rapide", L"Équilibré", L"Ultra"};
    for (int i = 0; i < 3; ++i) {
        if (st->qualityPreset == i) {
            rt->FillRoundedRectangle(D2D1::RoundedRect(st->rcQualSeg[i], 6.0f, 6.0f), brBtnHover.Get());
        }
        rt->DrawTextW(segLabels[i], static_cast<UINT32>(wcslen(segLabels[i])), st->fmtCenter.Get(),
                      st->rcQualSeg[i], st->qualityPreset == i ? brText.Get() : brMuted.Get());
    }

    // Primary high-contrast Connect button (off-white #F4F4F5 with dark text)
    bool hoverConnect = (st->hoverZone == HoverZone::ConnectBtn);
    rt->FillRoundedRectangle(D2D1::RoundedRect(st->rcConnectBtn, 8.0f, 8.0f),
                             hoverConnect ? brPrimaryHover.Get() : brPrimary.Get());
    rt->DrawTextW(L"Se connecter au PC distant", 26, st->fmtBtn.Get(), st->rcConnectBtn, brDarkText.Get());

    HRESULT hr = rt->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        st->rt.Reset();
    }
}

LRESULT CALLBACK launcherWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<LauncherState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_NCCREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            st = static_cast<LauncherState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            st->hwnd = hwnd;

            BOOL dark = TRUE;
            DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMUTABLE_DARK_MODE */, &dark, sizeof(dark));
            DWORD cornerPref = 2; /* DWMWCP_ROUND */
            DwmSetWindowAttribute(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &cornerPref, sizeof(cornerPref));
            return TRUE;
        }

        case WM_CREATE: {
            st->editFont = CreateFontW(15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            st->editBrush = CreateSolidBrush(RGB(30, 30, 34)); // #1E1E22

            HINSTANCE hInst = GetModuleHandleW(nullptr);
            auto makeEdit = [&](const wchar_t* text, int x, int y, int w, int h, INT_PTR id, DWORD extraStyle) {
                HWND e = CreateWindowExW(0, L"EDIT", text,
                                         WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_CENTER | extraStyle,
                                         x, y, w, h, hwnd, reinterpret_cast<HMENU>(id), hInst, nullptr);
                SendMessageW(e, WM_SETFONT, reinterpret_cast<WPARAM>(st->editFont), TRUE);
                return e;
            };

            AppConfig cfg = loadAppConfig();
            st->useVirtualDesktop = cfg.useVirtualDesktop;
            st->qualityPreset = cfg.qualityPreset;
            st->gpuEncoders = enumerateH264Encoders();
            st->hostGpuIndex = (cfg.hostGpuIndex >= 0 && cfg.hostGpuIndex < static_cast<int>(st->gpuEncoders.size()))
                                   ? cfg.hostGpuIndex : 0;

            st->hostPortEdit = makeEdit(std::to_wstring(cfg.hostPort).c_str(), 30, 219, 80, 18, IDC_HOST_PORT, ES_NUMBER);
            st->hostPinEdit = makeEdit(toWide(cfg.hostPin).c_str(), 138, 219, 88, 18, IDC_HOST_PIN, 0);
            st->clientIpEdit = makeEdit(toWide(cfg.lastIp).c_str(), 288, 309, 208, 18, IDC_CLIENT_IP, 0);
            st->clientPortEdit = makeEdit(std::to_wstring(cfg.clientPort).c_str(), 526, 309, 84, 18, IDC_CLIENT_PORT, ES_NUMBER);
            st->clientPinEdit = makeEdit(toWide(cfg.clientPin).c_str(), 638, 309, 112, 18, IDC_CLIENT_PIN, 0);

            st->localNameText = toWide(getComputerNameUtf8());
            std::vector<std::string> ips = getLocalLanIPs();
            if (ips.empty()) {
                st->localIpText = L"Aucune IP LAN";
            } else {
                st->localIpText = toWide(ips[0]);
            }

            SetTimer(hwnd, kTimerDiscoveryId, 4000, nullptr);
            startAsyncDiscovery(st);
            return 0;
        }

        case WM_NCHITTEST: {
            LRESULT hit = DefWindowProcW(hwnd, msg, wParam, lParam);
            if (hit == HTCLIENT && st) {
                POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ScreenToClient(hwnd, &pt);
                float fx = static_cast<float>(pt.x);
                float fy = static_cast<float>(pt.y);
                if (fy <= 42.0f && !hitTest(st->rcMinBtn, fx, fy) && !hitTest(st->rcCloseBtn, fx, fy)) {
                    return HTCAPTION;
                }
            }
            return hit;
        }

        case WM_ERASEBKGND:
            return 1;

        case WM_SIZE:
            if (st && st->rt) {
                st->rt->Resize(D2D1::SizeU(
                    std::max<UINT32>(1, LOWORD(lParam)),
                    std::max<UINT32>(1, HIWORD(lParam))
                ));
            }
            return 0;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            renderLauncher(st);
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_CTLCOLOREDIT: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            SetTextColor(hdc, RGB(244, 244, 245));
            SetBkColor(hdc, RGB(30, 30, 34));
            return reinterpret_cast<LRESULT>(st->editBrush);
        }

        case WM_COMMAND:
            if (HIWORD(wParam) == EN_SETFOCUS || HIWORD(wParam) == EN_KILLFOCUS) {
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_MOUSEMOVE: {
            if (!st) break;
            if (!st->trackingMouse) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                st->trackingMouse = true;
            }
            float x = static_cast<float>(GET_X_LPARAM(lParam));
            float y = static_cast<float>(GET_Y_LPARAM(lParam));
            HoverZone next = computeHoverZone(st, x, y);
            if (next != st->hoverZone) {
                st->hoverZone = next;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            if (st) {
                st->trackingMouse = false;
                if (st->hoverZone != HoverZone::None) {
                    st->hoverZone = HoverZone::None;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;

        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT && st && st->hoverZone != HoverZone::None) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            return DefWindowProcW(hwnd, msg, wParam, lParam);

        case WM_APP_TRAY:
            if (lParam == WM_LBUTTONUP || lParam == WM_LBUTTONDBLCLK) {
                removeTrayIcon(st);
                ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
            } else if (lParam == WM_RBUTTONUP) {
                POINT pt{};
                GetCursorPos(&pt);
                HMENU menu = CreatePopupMenu();
                AppendMenuW(menu, MF_STRING, 9001, L"Ouvrir Wave");
                AppendMenuW(menu, MF_STRING, 9002, L"Quitter complètement");
                SetForegroundWindow(hwnd);
                int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, hwnd, nullptr);
                DestroyMenu(menu);
                if (cmd == 9001) {
                    removeTrayIcon(st);
                    ShowWindow(hwnd, SW_RESTORE);
                    SetForegroundWindow(hwnd);
                } else if (cmd == 9002) {
                    removeTrayIcon(st);
                    DestroyWindow(hwnd);
                }
            }
            return 0;

        case WM_CLOSE:
            if (st && st->hostSession.isRunning()) {
                addTrayIcon(st);
                ShowWindow(hwnd, SW_HIDE);
                return 0;
            }
            DestroyWindow(hwnd);
            return 0;

        case WM_LBUTTONDOWN: {
            if (!st) break;
            float x = static_cast<float>(GET_X_LPARAM(lParam));
            float y = static_cast<float>(GET_Y_LPARAM(lParam));
            HoverZone z = computeHoverZone(st, x, y);

            switch (z) {
                case HoverZone::MinBtn:
                    ShowWindow(hwnd, SW_MINIMIZE);
                    return 0;
                case HoverZone::CloseBtn:
                    if (st->hostSession.isRunning()) {
                        addTrayIcon(st);
                        ShowWindow(hwnd, SW_HIDE);
                    } else {
                        PostMessageW(hwnd, WM_CLOSE, 0, 0);
                    }
                    return 0;
                case HoverZone::HostBtn:
                    if (st->hostSession.isRunning()) {
                        st->hostSession.stop();
                        st->hostStatusText = L"Hors ligne";
                    } else {
                        int portInt = _wtoi(getControlText(st->hostPortEdit).c_str());
                        uint16_t port = (portInt > 0 && portInt <= 65535) ? static_cast<uint16_t>(portInt) : kDefaultPort;
                        std::string pin = toUtf8(getControlText(st->hostPinEdit));
                        st->hostSession.start(port, pin, [hwnd](const std::wstring& s) {
                            PostMessageW(hwnd, WM_APP_HOST_STATUS, 0, reinterpret_cast<LPARAM>(new std::wstring(s)));
                        }, st->hostGpuIndex);
                    }
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                case HoverZone::GpuBtn:
                    if (!st->gpuEncoders.empty() && !st->hostSession.isRunning()) {
                        st->hostGpuIndex = (st->hostGpuIndex + 1) % static_cast<int>(st->gpuEncoders.size());
                        saveCurrentConfig(st);
                        InvalidateRect(hwnd, nullptr, FALSE);
                    }
                    return 0;
                case HoverZone::RefreshBtn:
                    startAsyncDiscovery(st);
                    return 0;
                case HoverZone::ToggleVDesktop:
                    st->useVirtualDesktop = !st->useVirtualDesktop;
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                case HoverZone::Qual0:
                case HoverZone::Qual1:
                case HoverZone::Qual2:
                    st->qualityPreset = static_cast<int>(z) - static_cast<int>(HoverZone::Qual0);
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                case HoverZone::ConnectBtn:
                    connectNow(st);
                    return 0;
                case HoverZone::Row0:
                case HoverZone::Row1:
                case HoverZone::Row2:
                case HoverZone::Row3: {
                    int idx = static_cast<int>(z) - static_cast<int>(HoverZone::Row0);
                    st->selectedHostIdx = idx;
                    const auto& h = st->discoveredHosts[idx];
                    SetWindowTextW(st->clientIpEdit, toWide(h.ip).c_str());
                    SetWindowTextW(st->clientPortEdit, std::to_wstring(h.port).c_str());
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
                default:
                    return 0;
            }
        }

        case WM_LBUTTONDBLCLK: {
            if (!st) break;
            float x = static_cast<float>(GET_X_LPARAM(lParam));
            float y = static_cast<float>(GET_Y_LPARAM(lParam));
            HoverZone z = computeHoverZone(st, x, y);
            if (z == HoverZone::Row0 || z == HoverZone::Row1 || z == HoverZone::Row2 || z == HoverZone::Row3) {
                int idx = static_cast<int>(z) - static_cast<int>(HoverZone::Row0);
                st->selectedHostIdx = idx;
                const auto& h = st->discoveredHosts[idx];
                SetWindowTextW(st->clientIpEdit, toWide(h.ip).c_str());
                SetWindowTextW(st->clientPortEdit, std::to_wstring(h.port).c_str());
                connectNow(st);
                return 0;
            }
            return 0;
        }

        case WM_TIMER:
            if (wParam == kTimerDiscoveryId && st && IsWindowVisible(hwnd)) {
                startAsyncDiscovery(st);
            }
            return 0;

        case WM_APP_HOSTS_FOUND: {
            auto* hostsPtr = reinterpret_cast<std::vector<DiscoveredHost>*>(lParam);
            if (hostsPtr && st) {
                st->scanning.store(false);
                st->discoveredHosts = std::move(*hostsPtr);
                delete hostsPtr;
                if (st->discoveredHosts.empty()) {
                    st->scanStatusText = L"Aucun PC détecté automatiquement";
                    st->selectedHostIdx = -1;
                } else {
                    st->scanStatusText = L"";
                    if (st->selectedHostIdx >= static_cast<int>(st->discoveredHosts.size())) {
                        st->selectedHostIdx = -1;
                    }
                }
                InvalidateRect(hwnd, nullptr, FALSE);
            } else {
                delete hostsPtr;
            }
            return 0;
        }

        case WM_APP_HOST_STATUS: {
            auto* textPtr = reinterpret_cast<std::wstring*>(lParam);
            if (textPtr) {
                if (st) {
                    st->hostStatusText = *textPtr;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                delete textPtr;
            }
            return 0;
        }

        case WM_DESTROY:
            KillTimer(hwnd, kTimerDiscoveryId);
            if (st) {
                saveCurrentConfig(st);
                removeTrayIcon(st);
                st->hostSession.stop();
                st->rt.Reset();
                if (st->editFont) DeleteObject(st->editFont);
                if (st->editBrush) DeleteObject(st->editBrush);
            }
            PostQuitMessage(0);
            return 0;

        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
} // namespace

int runLauncherGui() {
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    HICON hWaveIcon = LoadIconW(hInst, MAKEINTRESOURCEW(100));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = &launcherWndProc;
    wc.hInstance = hInst;
    wc.hIcon = hWaveIcon;
    wc.hIconSm = hWaveIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"WaveLauncherProClass";
    RegisterClassExW(&wc);

    auto state = std::make_unique<LauncherState>();

    DWORD style = WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU | WS_CLIPCHILDREN;
    HWND hwnd = CreateWindowExW(
        WS_EX_APPWINDOW,
        wc.lpszClassName,
        L"Wave",
        style,
        CW_USEDEFAULT, CW_USEDEFAULT,
        kWinW, kWinH,
        nullptr, nullptr, hInst, state.get()
    );

    if (!hwnd) return 1;

    int sx = GetSystemMetrics(SM_CXSCREEN);
    int sy = GetSystemMetrics(SM_CYSCREEN);
    SetWindowPos(hwnd, nullptr, (sx - kWinW) / 2, (sy - kWinH) / 2, kWinW, kWinH, SWP_NOZORDER);

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

} // namespace wave
