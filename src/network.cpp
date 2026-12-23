#include "network.hpp"

#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <algorithm>
#include <chrono>
#include <cstring>

namespace wave {

namespace {
constexpr uint32_t kMaxPayloadBytes = 32 * 1024 * 1024;
}

WinsockGuard::WinsockGuard() {
    WSADATA wsa{};
    ok_ = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
}

WinsockGuard::~WinsockGuard() {
    if (ok_) {
        WSACleanup();
    }
}

TcpSocket::TcpSocket(SOCKET s) : sock_(s) {
    if (valid()) {
        configureSocket();
    }
}

TcpSocket::~TcpSocket() {
    close();
}

TcpSocket::TcpSocket(TcpSocket&& other) noexcept : sock_(other.sock_) {
    other.sock_ = INVALID_SOCKET;
}

TcpSocket& TcpSocket::operator=(TcpSocket&& other) noexcept {
    if (this != &other) {
        close();
        sock_ = other.sock_;
        other.sock_ = INVALID_SOCKET;
    }
    return *this;
}

void TcpSocket::close() {
    if (sock_ != INVALID_SOCKET) {
        shutdown(sock_, SD_BOTH);
        closesocket(sock_);
        sock_ = INVALID_SOCKET;
    }
}

void TcpSocket::configureSocket() {
    BOOL nodelay = TRUE;
    setsockopt(sock_, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));

    int bufSize = 512 * 1024; // 512 KB: fits full JPEG bursts without blocking send()
    setsockopt(sock_, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));
    setsockopt(sock_, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));
}

void TcpSocket::setRecvTimeout(int timeoutMs) {
    if (!valid()) return;
    DWORD tv = static_cast<DWORD>(timeoutMs);
    setsockopt(sock_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
}

bool TcpSocket::listenOn(uint16_t port) {
    close();
    sock_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock_ == INVALID_SOCKET) return false;

    BOOL reuse = TRUE;
    setsockopt(sock_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);

    if (bind(sock_, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        close();
        return false;
    }

    if (listen(sock_, 4) == SOCKET_ERROR) {
        close();
        return false;
    }

    return true;
}

TcpSocket TcpSocket::acceptClient(std::string* outPeerIp) {
    if (!valid()) return TcpSocket{};

    sockaddr_in clientAddr{};
    int addrLen = sizeof(clientAddr);
    SOCKET client = accept(sock_, reinterpret_cast<sockaddr*>(&clientAddr), &addrLen);
    if (client == INVALID_SOCKET) {
        return TcpSocket{};
    }

    if (outPeerIp) {
        char buf[INET_ADDRSTRLEN]{};
        inet_ntop(AF_INET, &clientAddr.sin_addr, buf, sizeof(buf));
        *outPeerIp = buf;
    }

    return TcpSocket{client};
}

bool TcpSocket::connectTo(const std::string& host, uint16_t port, int timeoutMs) {
    close();

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    addrinfo* result = nullptr;
    std::string portStr = std::to_string(port);
    if (getaddrinfo(host.c_str(), portStr.c_str(), &hints, &result) != 0 || !result) {
        return false;
    }

    SOCKET s = socket(result->ai_family, result->ai_socktype, result->ai_protocol);
    if (s == INVALID_SOCKET) {
        freeaddrinfo(result);
        return false;
    }

    // Non-blocking connect with timeout
    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);

    int rc = connect(s, result->ai_addr, static_cast<int>(result->ai_addrlen));
    freeaddrinfo(result);

    if (rc == SOCKET_ERROR) {
        int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK) {
            closesocket(s);
            return false;
        }

        fd_set writeSet;
        FD_ZERO(&writeSet);
        FD_SET(s, &writeSet);

        fd_set errSet;
        FD_ZERO(&errSet);
        FD_SET(s, &errSet);

        timeval tv{};
        tv.tv_sec = timeoutMs / 1000;
        tv.tv_usec = (timeoutMs % 1000) * 1000;

        int sel = select(0, nullptr, &writeSet, &errSet, &tv);
        if (sel <= 0 || FD_ISSET(s, &errSet) || !FD_ISSET(s, &writeSet)) {
            closesocket(s);
            return false;
        }

        int soError = 0;
        int len = sizeof(soError);
        getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soError), &len);
        if (soError != 0) {
            closesocket(s);
            return false;
        }
    }

    // Restore blocking mode
    u_long blocking = 0;
    ioctlsocket(s, FIONBIO, &blocking);

    sock_ = s;
    configureSocket();
    return true;
}

bool TcpSocket::sendAll(const uint8_t* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int n = send(sock_, reinterpret_cast<const char*>(data + sent), static_cast<int>(len - sent), 0);
        if (n <= 0) {
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool TcpSocket::recvAll(uint8_t* data, size_t len) {
    size_t received = 0;
    while (received < len) {
        int n = recv(sock_, reinterpret_cast<char*>(data + received), static_cast<int>(len - received), 0);
        if (n <= 0) {
            return false;
        }
        received += static_cast<size_t>(n);
    }
    return true;
}

bool TcpSocket::enableEncryption(const std::string& pin, const uint8_t clientNonce[16], const uint8_t serverNonce[16]) {
    auto c = std::make_shared<SessionCipher>();
    if (!c->initFromHandshake(pin, clientNonce, serverNonce)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(sendMutex_);
    cipher_ = std::move(c);
    return true;
}

bool TcpSocket::sendPacket(PacketType type, const void* payload, uint32_t size) {
    std::lock_guard<std::mutex> lock(sendMutex_);
    if (!valid()) return false;

    const uint8_t* outPtr = static_cast<const uint8_t*>(payload);
    uint32_t outSize = size;
    std::vector<uint8_t> encBuf;

    if (cipher_ && cipher_->enabled()) {
        uint64_t seq = txSeq_.fetch_add(1);
        if (!cipher_->encrypt(outPtr ? outPtr : reinterpret_cast<const uint8_t*>(""), size, encBuf, seq)) {
            return false;
        }
        outPtr = encBuf.data();
        outSize = static_cast<uint32_t>(encBuf.size());
    }

    PacketHeader hdr;
    hdr.magic = kProtocolMagic;
    hdr.version = kProtocolVersion;
    hdr.type = static_cast<uint16_t>(type);
    hdr.payloadSize = outSize;

    if (!sendAll(reinterpret_cast<const uint8_t*>(&hdr), sizeof(hdr))) {
        return false;
    }
    if (outSize > 0 && outPtr) {
        if (!sendAll(outPtr, outSize)) {
            return false;
        }
    }
    return true;
}

bool TcpSocket::recvPacket(PacketType& outType, std::vector<uint8_t>& outPayload) {
    if (!valid()) return false;

    PacketHeader hdr{};
    if (!recvAll(reinterpret_cast<uint8_t*>(&hdr), sizeof(hdr))) {
        return false;
    }
    if (hdr.magic != kProtocolMagic || hdr.version != kProtocolVersion) {
        return false;
    }
    if (hdr.payloadSize > kMaxPayloadBytes) {
        return false;
    }

    outType = static_cast<PacketType>(hdr.type);
    outPayload.resize(hdr.payloadSize);
    if (hdr.payloadSize > 0) {
        if (!recvAll(outPayload.data(), hdr.payloadSize)) {
            return false;
        }
    }

    if (cipher_ && cipher_->enabled()) {
        std::vector<uint8_t> plain;
        if (!cipher_->decrypt(outPayload.data(), outPayload.size(), plain)) {
            return false;
        }
        outPayload.swap(plain);
    }
    return true;
}

std::vector<std::string> getLocalLanIPs() {
    std::vector<std::string> ips;
    ULONG bufLen = 16384;
    std::vector<uint8_t> buffer(bufLen);

    auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    ULONG rc = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                    nullptr, addrs, &bufLen);
    if (rc == ERROR_BUFFER_OVERFLOW) {
        buffer.resize(bufLen);
        addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
        rc = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                  nullptr, addrs, &bufLen);
    }
    if (rc != NO_ERROR) {
        return ips;
    }

    for (auto* adapter = addrs; adapter != nullptr; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp) continue;
        if (adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;

        for (auto* unicast = adapter->FirstUnicastAddress; unicast != nullptr; unicast = unicast->Next) {
            if (!unicast->Address.lpSockaddr || unicast->Address.lpSockaddr->sa_family != AF_INET) continue;
            auto* sin = reinterpret_cast<sockaddr_in*>(unicast->Address.lpSockaddr);
            char str[INET_ADDRSTRLEN]{};
            if (inet_ntop(AF_INET, &sin->sin_addr, str, sizeof(str))) {
                std::string ip(str);
                if (ip != "127.0.0.1" && ip.rfind("169.254.", 0) != 0) {
                    if (std::find(ips.begin(), ips.end(), ip) == ips.end()) {
                        ips.push_back(ip);
                    }
                }
            }
        }
    }
    return ips;
}

std::string getComputerNameUtf8() {
    wchar_t buf[MAX_COMPUTERNAME_LENGTH + 1]{};
    DWORD len = MAX_COMPUTERNAME_LENGTH + 1;
    if (!GetComputerNameW(buf, &len)) {
        return "PC-Windows";
    }
    int utf8Len = WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(len), nullptr, 0, nullptr, nullptr);
    std::string out(utf8Len > 0 ? utf8Len : 0, '\0');
    if (utf8Len > 0) {
        WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(len), out.data(), utf8Len, nullptr, nullptr);
    }
    return out;
}

std::vector<DiscoveredHost> discoverLanHosts(int timeoutMs) {
    std::vector<DiscoveredHost> results;

    SOCKET udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (udp == INVALID_SOCKET) {
        return results;
    }

    BOOL broadcast = TRUE;
    setsockopt(udp, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&broadcast), sizeof(broadcast));

    sockaddr_in bindAddr{};
    bindAddr.sin_family = AF_INET;
    bindAddr.sin_addr.s_addr = INADDR_ANY;
    bindAddr.sin_port = 0;
    if (bind(udp, reinterpret_cast<const sockaddr*>(&bindAddr), sizeof(bindAddr)) == SOCKET_ERROR) {
        closesocket(udp);
        return results;
    }

    DiscoveryProbe probe{};
    probe.magic = kDiscoveryMagic;
    probe.version = kProtocolVersion;

    // 1. Global broadcast
    sockaddr_in bcastAddr{};
    bcastAddr.sin_family = AF_INET;
    bcastAddr.sin_addr.s_addr = INADDR_BROADCAST;
    bcastAddr.sin_port = htons(kDiscoveryPort);
    sendto(udp, reinterpret_cast<const char*>(&probe), sizeof(probe), 0,
           reinterpret_cast<const sockaddr*>(&bcastAddr), sizeof(bcastAddr));

    // 2. Directed subnet broadcasts for each active interface
    INTERFACE_INFO ifaces[32]{};
    DWORD bytesReturned = 0;
    if (WSAIoctl(udp, SIO_GET_INTERFACE_LIST, nullptr, 0, ifaces, sizeof(ifaces), &bytesReturned, nullptr, nullptr) == 0) {
        DWORD count = bytesReturned / sizeof(INTERFACE_INFO);
        for (DWORD i = 0; i < count; ++i) {
            if (!(ifaces[i].iiFlags & IFF_UP) || (ifaces[i].iiFlags & IFF_LOOPBACK)) continue;
            if (ifaces[i].iiAddress.Address.sa_family != AF_INET) continue;
            uint32_t ip = ifaces[i].iiAddress.AddressIn.sin_addr.s_addr;
            uint32_t mask = ifaces[i].iiNetmask.AddressIn.sin_addr.s_addr;
            uint32_t directedBcast = ip | ~mask;

            sockaddr_in target{};
            target.sin_family = AF_INET;
            target.sin_addr.s_addr = directedBcast;
            target.sin_port = htons(kDiscoveryPort);
            sendto(udp, reinterpret_cast<const char*>(&probe), sizeof(probe), 0,
                   reinterpret_cast<const sockaddr*>(&target), sizeof(target));
        }
    }

    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (true) {
        auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()
        ).count();
        if (remaining <= 0) break;

        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(udp, &readSet);

        timeval tv{};
        tv.tv_sec = static_cast<long>(remaining / 1000);
        tv.tv_usec = static_cast<long>((remaining % 1000) * 1000);

        int sel = select(0, &readSet, nullptr, nullptr, &tv);
        if (sel <= 0) break;

        DiscoveryReply reply{};
        sockaddr_in fromAddr{};
        int fromLen = sizeof(fromAddr);
        int n = recvfrom(udp, reinterpret_cast<char*>(&reply), sizeof(reply), 0,
                         reinterpret_cast<sockaddr*>(&fromAddr), &fromLen);
        if (n >= static_cast<int>(sizeof(DiscoveryReply)) &&
            reply.magic == kDiscoveryMagic &&
            reply.version == kProtocolVersion) {
            char ipBuf[INET_ADDRSTRLEN]{};
            inet_ntop(AF_INET, &fromAddr.sin_addr, ipBuf, sizeof(ipBuf));
            reply.computerName[sizeof(reply.computerName) - 1] = '\0';

            DiscoveredHost host;
            host.ip = ipBuf;
            host.name = reply.computerName;
            host.port = reply.tcpPort;
            host.screenWidth = reply.screenWidth;
            host.screenHeight = reply.screenHeight;
            host.requiresPin = (reply.requiresPin != 0);

            bool exists = false;
            for (const auto& h : results) {
                if (h.ip == host.ip && h.port == host.port) {
                    exists = true;
                    break;
                }
            }
            if (!exists) {
                results.push_back(std::move(host));
            }
        }
    }

    closesocket(udp);
    return results;
}

} // namespace wave
