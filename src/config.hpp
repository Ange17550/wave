#pragma once

#include <cstdint>
#include <string>

namespace wave {

struct AppConfig {
    uint16_t hostPort = 45678;
    std::string hostPin = "1234";
    std::string lastIp;
    uint16_t clientPort = 45678;
    std::string clientPin = "1234";
    bool useVirtualDesktop = true;
    int qualityPreset = 1;
    int hostGpuIndex = 0;
};

AppConfig loadAppConfig();
void saveAppConfig(const AppConfig& cfg);

} // namespace wave
