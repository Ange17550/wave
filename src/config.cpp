#include "config.hpp"

#include <windows.h>
#include <shlobj.h>
#include <filesystem>
#include <fstream>

namespace wave {

namespace {
std::filesystem::path getConfigPath() {
    wchar_t* localAppData = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData)) && localAppData) {
        std::filesystem::path p(localAppData);
        CoTaskMemFree(localAppData);
        p /= L"Wave";
        std::error_code ec;
        std::filesystem::create_directories(p, ec);
        return p / L"config.ini";
    }
    return L"wave_config.ini";
}

std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}
} // namespace

AppConfig loadAppConfig() {
    AppConfig cfg;
    std::ifstream in(getConfigPath());
    if (!in.is_open()) return cfg;

    std::string line;
    while (std::getline(in, line)) {
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trim(line.substr(0, eq));
        std::string val = trim(line.substr(eq + 1));

        if (key == "host_port") {
            int p = std::atoi(val.c_str());
            if (p > 0 && p <= 65535) cfg.hostPort = static_cast<uint16_t>(p);
        } else if (key == "host_pin") {
            cfg.hostPin = val;
        } else if (key == "last_ip") {
            cfg.lastIp = val;
        } else if (key == "client_port") {
            int p = std::atoi(val.c_str());
            if (p > 0 && p <= 65535) cfg.clientPort = static_cast<uint16_t>(p);
        } else if (key == "client_pin") {
            cfg.clientPin = val;
        } else if (key == "use_vdesktop") {
            cfg.useVirtualDesktop = (val != "0");
        } else if (key == "quality_preset") {
            int q = std::atoi(val.c_str());
            if (q >= 0 && q <= 2) cfg.qualityPreset = q;
        } else if (key == "host_gpu") {
            int g = std::atoi(val.c_str());
            if (g >= 0) cfg.hostGpuIndex = g;
        }
    }
    return cfg;
}

void saveAppConfig(const AppConfig& cfg) {
    std::ofstream out(getConfigPath(), std::ios::trunc);
    if (!out.is_open()) return;
    out << "host_port=" << cfg.hostPort << "\n";
    out << "host_pin=" << cfg.hostPin << "\n";
    out << "last_ip=" << cfg.lastIp << "\n";
    out << "client_port=" << cfg.clientPort << "\n";
    out << "client_pin=" << cfg.clientPin << "\n";
    out << "use_vdesktop=" << (cfg.useVirtualDesktop ? 1 : 0) << "\n";
    out << "quality_preset=" << cfg.qualityPreset << "\n";
    out << "host_gpu=" << cfg.hostGpuIndex << "\n";
}

} // namespace wave
