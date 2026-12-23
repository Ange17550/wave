#pragma once

#include "crypto.hpp"
#include "protocol.hpp"
#include <winsock2.h>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace wave {

class WinsockGuard {
public:
    WinsockGuard();
    ~WinsockGuard();
    WinsockGuard(const WinsockGuard&) = delete;
    WinsockGuard& operator=(const WinsockGuard&) = delete;

    bool ok() const { return ok_; }

private:
    bool ok_ = false;
};

class TcpSocket {
public:
    TcpSocket() = default;
    explicit TcpSocket(SOCKET s);
    ~TcpSocket();

    TcpSocket(const TcpSocket&) = delete;
    TcpSocket& operator=(const TcpSocket&) = delete;
    TcpSocket(TcpSocket&& other) noexcept;
    TcpSocket& operator=(TcpSocket&& other) noexcept;

    bool valid() const { return sock_ != INVALID_SOCKET; }
    void close();

    bool listenOn(uint16_t port);
    TcpSocket acceptClient(std::string* outPeerIp = nullptr);
    bool connectTo(const std::string& host, uint16_t port, int timeoutMs = 5000);

    bool sendPacket(PacketType type, const void* payload, uint32_t size);
    bool recvPacket(PacketType& outType, std::vector<uint8_t>& outPayload);

    void setRecvTimeout(int timeoutMs);
    bool enableEncryption(const std::string& pin, const uint8_t clientNonce[16], const uint8_t serverNonce[16]);

private:
    bool sendAll(const uint8_t* data, size_t len);
    bool recvAll(uint8_t* data, size_t len);
    void configureSocket();

    SOCKET sock_ = INVALID_SOCKET;
    std::mutex sendMutex_;
    std::shared_ptr<SessionCipher> cipher_;
    std::atomic<uint64_t> txSeq_{1};
};

struct DiscoveredHost {
    std::string ip;
    std::string name;
    uint16_t port = kDefaultPort;
    uint16_t screenWidth = 0;
    uint16_t screenHeight = 0;
    bool requiresPin = false;
};

std::vector<std::string> getLocalLanIPs();
std::string getComputerNameUtf8();
std::vector<DiscoveredHost> discoverLanHosts(int timeoutMs = 650);

} // namespace wave
