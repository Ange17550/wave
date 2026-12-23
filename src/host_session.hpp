#pragma once

#include "network.hpp"
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace wave {

class HostSession {
public:
    using StatusCallback = std::function<void(const std::wstring&)>;

    HostSession();
    ~HostSession();

    bool start(uint16_t port, const std::string& pin, StatusCallback onStatus = nullptr, int preferredGpuIndex = 0);
    void stop();

    bool isRunning() const { return running_.load(); }

private:
    void serverLoop(uint16_t port, std::string pin, int preferredGpuIndex);
    void discoveryLoop(uint16_t tcpPort, bool requiresPin);
    void handleClient(TcpSocket client, const std::string& peerIp, const std::string& expectedPin, int preferredGpuIndex);
    void reportStatus(const std::wstring& msg);

    std::atomic<bool> running_{false};
    TcpSocket listenSock_;
    std::mutex activeClientMutex_;
    TcpSocket* activeClientPtr_ = nullptr;
    SOCKET discoverySock_ = INVALID_SOCKET;
    std::thread serverThread_;
    std::thread discoveryThread_;
    StatusCallback onStatus_;
};

} // namespace wave
