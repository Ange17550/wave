#include "client_window.hpp"
#include "host_session.hpp"
#include "launcher_gui.hpp"
#include "network.hpp"

#include <windows.h>
#include <shellapi.h>
#include <objbase.h>
#include <iostream>
#include <string>

namespace {
std::string toUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string out(len > 0 ? len - 1 : 0, '\0');
    if (len > 1) {
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, out.data(), len, nullptr, nullptr);
    }
    return out;
}
} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    wave::WinsockGuard wsa;
    if (!wsa.ok()) {
        MessageBoxW(nullptr, L"Impossible d'initialiser Winsock2.", L"Wave", MB_OK | MB_ICONERROR);
        if (SUCCEEDED(comHr)) CoUninitialize();
        return 1;
    }

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    bool hostMode = false;
    std::string connectIp;
    uint16_t port = wave::kDefaultPort;
    std::string pin = "1234";
    bool useVDesktop = true;

    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--host") {
            hostMode = true;
        } else if (arg == L"--connect" && i + 1 < argc) {
            connectIp = toUtf8(argv[++i]);
        } else if (arg == L"--port" && i + 1 < argc) {
            int p = _wtoi(argv[++i]);
            if (p > 0 && p <= 65535) port = static_cast<uint16_t>(p);
        } else if (arg == L"--pin" && i + 1 < argc) {
            pin = toUtf8(argv[++i]);
        } else if (arg == L"--no-vdesktop") {
            useVDesktop = false;
        }
    }
    if (argv) LocalFree(argv);

    int exitCode = 0;

    if (hostMode) {
        AttachConsole(ATTACH_PARENT_PROCESS);
        wave::HostSession host;
        if (!host.start(port, pin, nullptr)) {
            MessageBoxW(nullptr, L"Impossible de démarrer le serveur Wave.", L"Wave", MB_OK | MB_ICONERROR);
            exitCode = 1;
        } else {
            MessageBoxW(nullptr,
                        (L"Serveur Wave actif sur le port " + std::to_wstring(port) + L".\nCliquez sur OK pour arrêter le serveur.").c_str(),
                        L"Wave - Mode Hôte", MB_OK | MB_ICONINFORMATION);
            host.stop();
        }
    } else if (!connectIp.empty()) {
        wave::ClientWindow viewer;
        std::wstring err;
        if (!viewer.run(connectIp, port, pin, useVDesktop, 1, err)) {
            MessageBoxW(nullptr, err.c_str(), L"Wave - Erreur de connexion", MB_OK | MB_ICONERROR);
            exitCode = 1;
        }
    } else {
        exitCode = wave::runLauncherGui();
    }

    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }
    ExitProcess(static_cast<UINT>(exitCode));
}
