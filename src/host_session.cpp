#include "host_session.hpp"

#include "audio_stream.hpp"
#include "clipboard.hpp"
#include "crypto.hpp"
#include "gamepad.hpp"
#include "h264_codec.hpp"
#include "image_codec.hpp"
#include "input_inject.hpp"
#include "screen_capture.hpp"

#include <objbase.h>
#include <shlobj.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace wave {

namespace {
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

bool computeDirtyRect(const std::vector<uint8_t>& prev, const std::vector<uint8_t>& curr,
                      uint16_t width, uint16_t height,
                      uint16_t& outX, uint16_t& outY, uint16_t& outW, uint16_t& outH) {
    if (prev.size() != curr.size() || width == 0 || height == 0) {
        outX = 0; outY = 0; outW = width; outH = height;
        return true;
    }

    const size_t rowBytes = static_cast<size_t>(width) * 4;
    uint16_t minY = height, maxY = 0;
    uint16_t minX = width, maxX = 0;

    for (uint16_t y = 0; y < height; ++y) {
        const uint8_t* pRow = prev.data() + static_cast<size_t>(y) * rowBytes;
        const uint8_t* cRow = curr.data() + static_cast<size_t>(y) * rowBytes;
        if (std::memcmp(pRow, cRow, rowBytes) != 0) {
            if (y < minY) minY = y;
            if (y > maxY) maxY = y;

            // Find leftmost and rightmost changed pixel in this row
            const auto* p32 = reinterpret_cast<const uint32_t*>(pRow);
            const auto* c32 = reinterpret_cast<const uint32_t*>(cRow);
            uint16_t xL = 0;
            while (xL < minX && p32[xL] == c32[xL]) ++xL;
            if (xL < minX) minX = xL;

            uint16_t xR = width - 1;
            while (xR > maxX && p32[xR] == c32[xR]) --xR;
            if (xR > maxX) maxX = xR;
        }
    }

    if (minY > maxY || minX > maxX) {
        return false; // Identical frame
    }

    // Align to 8-pixel JPEG MCU boundaries
    outX = static_cast<uint16_t>(minX & ~7U);
    outY = static_cast<uint16_t>(minY & ~7U);
    uint16_t endX = std::min<uint16_t>(width, static_cast<uint16_t>((maxX + 8U) & ~7U));
    uint16_t endY = std::min<uint16_t>(height, static_cast<uint16_t>((maxY + 8U) & ~7U));
    outW = endX - outX;
    outH = endY - outY;
    return outW > 0 && outH > 0;
}
} // namespace

HostSession::HostSession() = default;

HostSession::~HostSession() {
    stop();
}

void HostSession::reportStatus(const std::wstring& msg) {
    if (onStatus_) {
        onStatus_(msg);
    }
}

bool HostSession::start(uint16_t port, const std::string& pin, StatusCallback onStatus, int preferredGpuIndex) {
    if (running_.load()) return false;
    onStatus_ = std::move(onStatus);

    if (!listenSock_.listenOn(port)) {
        reportStatus(L"Erreur : impossible d'écouter sur le port " + std::to_wstring(port));
        return false;
    }

    running_.store(true);
    serverThread_ = std::thread(&HostSession::serverLoop, this, port, pin, preferredGpuIndex);
    discoveryThread_ = std::thread(&HostSession::discoveryLoop, this, port, !pin.empty());
    return true;
}

void HostSession::stop() {
    running_.store(false);
    SetThreadExecutionState(ES_CONTINUOUS);
    listenSock_.close();
    {
        std::lock_guard<std::mutex> lock(activeClientMutex_);
        if (activeClientPtr_) {
            activeClientPtr_->close();
        }
    }
    if (discoverySock_ != INVALID_SOCKET) {
        shutdown(discoverySock_, SD_BOTH);
        closesocket(discoverySock_);
        discoverySock_ = INVALID_SOCKET;
    }
    if (serverThread_.joinable()) {
        serverThread_.join();
    }
    if (discoveryThread_.joinable()) {
        discoveryThread_.join();
    }
}

void HostSession::discoveryLoop(uint16_t tcpPort, bool requiresPin) {
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return;

    BOOL reuse = TRUE;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(kDiscoveryPort);
    if (bind(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        closesocket(s);
        return;
    }

    discoverySock_ = s;
    std::string hostName = getComputerNameUtf8();
    uint16_t sw = static_cast<uint16_t>(GetSystemMetrics(SM_CXSCREEN));
    uint16_t sh = static_cast<uint16_t>(GetSystemMetrics(SM_CYSCREEN));

    while (running_.load()) {
        DiscoveryProbe probe{};
        sockaddr_in fromAddr{};
        int fromLen = sizeof(fromAddr);
        int n = recvfrom(s, reinterpret_cast<char*>(&probe), sizeof(probe), 0,
                         reinterpret_cast<sockaddr*>(&fromAddr), &fromLen);
        if (n <= 0) {
            break;
        }
        if (n >= static_cast<int>(sizeof(DiscoveryProbe)) &&
            probe.magic == kDiscoveryMagic &&
            probe.version == kProtocolVersion) {
            DiscoveryReply reply{};
            reply.magic = kDiscoveryMagic;
            reply.version = kProtocolVersion;
            reply.tcpPort = tcpPort;
            reply.screenWidth = sw;
            reply.screenHeight = sh;
            reply.requiresPin = requiresPin ? 1 : 0;
            strncpy_s(reply.computerName, hostName.c_str(), _TRUNCATE);

            sendto(s, reinterpret_cast<const char*>(&reply), sizeof(reply), 0,
                   reinterpret_cast<const sockaddr*>(&fromAddr), fromLen);
        }
    }
}

void HostSession::serverLoop(uint16_t port, std::string pin, int preferredGpuIndex) {
    // Keep the Host PC awake while the server is listening (even if the monitor is off)
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
    reportStatus(L"Serveur actif sur le port " + std::to_wstring(port) + L". En attente de connexion...");

    while (running_.load()) {
        std::string peerIp;
        TcpSocket client = listenSock_.acceptClient(&peerIp);
        if (!client.valid()) {
            if (running_.load()) {
                Sleep(100);
            }
            continue;
        }

        reportStatus(L"Connexion entrante depuis " + toWide(peerIp) + L"...");
        handleClient(std::move(client), peerIp, pin, preferredGpuIndex);
        if (running_.load()) {
            reportStatus(L"Client déconnecté. En attente de connexion...");
        }
    }
}

void HostSession::handleClient(TcpSocket client, const std::string& peerIp,
                               const std::string& expectedPin, int preferredGpuIndex) {
    HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    // 1. Handshake
    client.setRecvTimeout(5000);
    PacketType type{};
    std::vector<uint8_t> payload;
    if (!client.recvPacket(type, payload) || type != PacketType::Hello || payload.size() < sizeof(HelloPayload)) {
        if (SUCCEEDED(comHr)) CoUninitialize();
        return;
    }

    HelloPayload hello{};
    std::memcpy(&hello, payload.data(), sizeof(HelloPayload));
    hello.pin[sizeof(hello.pin) - 1] = '\0';
    std::string clientPin(hello.pin);

    if (!expectedPin.empty() && clientPin != expectedPin) {
        AuthResultPayload res{};
        res.ok = 0;
        strncpy_s(res.message, "Code PIN incorrect", _TRUNCATE);
        client.sendPacket(PacketType::AuthResult, &res, sizeof(res));
        reportStatus(L"Connexion refusée (" + toWide(peerIp) + L") : PIN incorrect.");
        if (SUCCEEDED(comHr)) CoUninitialize();
        return;
    }

    // Wake display if Windows put it to sleep, and keep system + display active during session
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
    INPUT wakeIn{};
    wakeIn.type = INPUT_MOUSE;
    wakeIn.mi.dwFlags = MOUSEEVENTF_MOVE;
    SendInput(1, &wakeIn, sizeof(INPUT));

    ScreenCapture capture;
    ImageCodec codec;
    if (!capture.init(0) || !codec.init()) {
        AuthResultPayload res{};
        res.ok = 0;
        strncpy_s(res.message, "Capture ecran indisponible", _TRUNCATE);
        client.sendPacket(PacketType::AuthResult, &res, sizeof(res));
        if (SUCCEEDED(comHr)) CoUninitialize();
        return;
    }

    AuthResultPayload res{};
    res.ok = 1;
    res.screenWidth = capture.width();
    res.screenHeight = capture.height();
    res.monitorCount = capture.monitorCount();
    res.encryptionEnabled = 1;
    SessionCipher::generateRandomBytes(res.serverNonce, sizeof(res.serverNonce));

    H264Encoder h264Probe;
    res.h264Supported = h264Probe.init(capture.width(), capture.height(), 8000000, 60, preferredGpuIndex) ? 1 : 0;
    h264Probe.shutdown();

    strncpy_s(res.hostName, getComputerNameUtf8().c_str(), _TRUNCATE);
    strncpy_s(res.message, "OK", _TRUNCATE);
    if (!client.sendPacket(PacketType::AuthResult, &res, sizeof(res))) {
        if (SUCCEEDED(comHr)) CoUninitialize();
        return;
    }

    client.enableEncryption(expectedPin, hello.clientNonce, res.serverNonce);
    client.setRecvTimeout(0);
    {
        std::lock_guard<std::mutex> lock(activeClientMutex_);
        activeClientPtr_ = &client;
    }
    reportStatus(L"Connecté (chiffré AES-256) à " + toWide(peerIp) + L" (" +
                 std::to_wstring(capture.width()) + L"x" + std::to_wstring(capture.height()) + L")");

    std::atomic<bool> sessionAlive{true};
    std::atomic<int> jpegQuality{75};
    std::atomic<int> targetFps{120};
    std::atomic<bool> useH264{false};
    std::atomic<int> requestedMonitor{-1};

    std::mutex rectMutex;
    RECT currentMonRect = capture.monitorRect();

    std::mutex clipMutex;
    std::string lastClipText;
    DWORD lastClipSeq = GetClipboardSequenceNumber();

    GamepadInjector gamepad;
    gamepad.init([&client](uint8_t idx, uint16_t left, uint16_t right) {
        GamepadRumblePayload r{idx, left, right};
        client.sendPacket(PacketType::GamepadRumble, &r, sizeof(r));
    });

    AudioPlayer micPlayer;
    bool micReady = micPlayer.init();

    struct ActiveFile {
        std::ofstream stream;
        std::wstring path;
    };
    std::unordered_map<uint32_t, ActiveFile> activeFiles;

    auto getDropDir = []() -> std::filesystem::path {
        wchar_t* desktop = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop)) && desktop) {
            std::filesystem::path p(desktop);
            CoTaskMemFree(desktop);
            p /= L"Wave_Recus";
            std::error_code ec;
            std::filesystem::create_directories(p, ec);
            return p;
        }
        return L"Wave_Recus";
    };

    // 2. Input & control receiver thread
    std::thread recvThread([&]() {
        PacketType pktType{};
        std::vector<uint8_t> pktPayload;
        while (running_.load() && sessionAlive.load()) {
            if (!client.recvPacket(pktType, pktPayload)) {
                sessionAlive.store(false);
                break;
            }
            RECT monRect{};
            {
                std::lock_guard<std::mutex> lock(rectMutex);
                monRect = currentMonRect;
            }

            switch (pktType) {
                case PacketType::MouseMove: {
                    if (pktPayload.size() >= sizeof(MouseMovePayload)) {
                        MouseMovePayload m{};
                        std::memcpy(&m, pktPayload.data(), sizeof(m));
                        injectMouseMove(m.normX, m.normY, monRect);
                    }
                    break;
                }
                case PacketType::MouseDelta: {
                    if (pktPayload.size() >= sizeof(MouseDeltaPayload)) {
                        MouseDeltaPayload m{};
                        std::memcpy(&m, pktPayload.data(), sizeof(m));
                        injectMouseDelta(m.dx, m.dy);
                    }
                    break;
                }
                case PacketType::MouseButton: {
                    if (pktPayload.size() >= sizeof(MouseButtonPayload)) {
                        MouseButtonPayload m{};
                        std::memcpy(&m, pktPayload.data(), sizeof(m));
                        injectMouseButton(m.button, m.down != 0, m.normX, m.normY, monRect);
                    }
                    break;
                }
                case PacketType::MouseWheel: {
                    if (pktPayload.size() >= sizeof(MouseWheelPayload)) {
                        MouseWheelPayload m{};
                        std::memcpy(&m, pktPayload.data(), sizeof(m));
                        injectMouseWheel(m.delta, m.horizontal != 0);
                    }
                    break;
                }
                case PacketType::KeyEvent: {
                    if (pktPayload.size() >= sizeof(KeyEventPayload)) {
                        KeyEventPayload k{};
                        std::memcpy(&k, pktPayload.data(), sizeof(k));
                        injectKeyEvent(k.vk, k.scan, k.down != 0, k.extended != 0);
                    }
                    break;
                }
                case PacketType::Ping: {
                    if (pktPayload.size() >= sizeof(PingPayload)) {
                        client.sendPacket(PacketType::Pong, pktPayload.data(), sizeof(PingPayload));
                    }
                    break;
                }
                case PacketType::QualityConfig: {
                    if (pktPayload.size() >= sizeof(QualityConfigPayload)) {
                        QualityConfigPayload q{};
                        std::memcpy(&q, pktPayload.data(), sizeof(q));
                        jpegQuality.store(std::clamp<int>(q.jpegQuality, 20, 95));
                        targetFps.store(std::clamp<int>(q.targetFps, 15, 60));
                        useH264.store(q.useH264 != 0);
                    }
                    break;
                }
                case PacketType::GamepadState: {
                    if (pktPayload.size() >= sizeof(GamepadStatePayload)) {
                        GamepadStatePayload gp{};
                        std::memcpy(&gp, pktPayload.data(), sizeof(gp));
                        gamepad.applyState(gp);
                    }
                    break;
                }
                case PacketType::MicAudioFrame: {
                    if (micReady && pktPayload.size() > sizeof(AudioFrameHeader)) {
                        micPlayer.writePcm(pktPayload.data() + sizeof(AudioFrameHeader),
                                           pktPayload.size() - sizeof(AudioFrameHeader));
                    }
                    break;
                }
                case PacketType::FileBegin: {
                    if (pktPayload.size() >= sizeof(FileBeginPayload)) {
                        FileBeginPayload fb{};
                        std::memcpy(&fb, pktPayload.data(), sizeof(fb));
                        fb.fileName[sizeof(fb.fileName) - 1] = '\0';
                        std::filesystem::path rawName = toWide(fb.fileName);
                        std::wstring safeName = rawName.filename().wstring();
                        if (!safeName.empty()) {
                            std::filesystem::path outPath = getDropDir() / safeName;
                            ActiveFile af;
                            af.path = outPath.wstring();
                            af.stream.open(outPath, std::ios::binary | std::ios::trunc);
                            if (af.stream.is_open()) {
                                activeFiles[fb.transferId] = std::move(af);
                            }
                        }
                    }
                    break;
                }
                case PacketType::FileChunk: {
                    if (pktPayload.size() > sizeof(FileChunkPayloadHeader)) {
                        FileChunkPayloadHeader fc{};
                        std::memcpy(&fc, pktPayload.data(), sizeof(fc));
                        auto it = activeFiles.find(fc.transferId);
                        if (it != activeFiles.end() && it->second.stream.is_open()) {
                            it->second.stream.write(
                                reinterpret_cast<const char*>(pktPayload.data() + sizeof(fc)),
                                static_cast<std::streamsize>(pktPayload.size() - sizeof(fc))
                            );
                        }
                    }
                    break;
                }
                case PacketType::FileEnd: {
                    if (pktPayload.size() >= sizeof(FileEndPayload)) {
                        FileEndPayload fe{};
                        std::memcpy(&fe, pktPayload.data(), sizeof(fe));
                        auto it = activeFiles.find(fe.transferId);
                        if (it != activeFiles.end()) {
                            it->second.stream.close();
                            reportStatus(L"Fichier reçu : " + it->second.path);
                            activeFiles.erase(it);
                        }
                    }
                    break;
                }
                case PacketType::SwitchMonitor: {
                    if (pktPayload.size() >= sizeof(SwitchMonitorPayload)) {
                        SwitchMonitorPayload sm{};
                        std::memcpy(&sm, pktPayload.data(), sizeof(sm));
                        requestedMonitor.store(sm.monitorIndex);
                    }
                    break;
                }
                case PacketType::ClipboardText: {
                    if (!pktPayload.empty() && pktPayload.size() <= 512 * 1024) {
                        std::string txt(reinterpret_cast<const char*>(pktPayload.data()), pktPayload.size());
                        {
                            std::lock_guard<std::mutex> lock(clipMutex);
                            lastClipText = txt;
                        }
                        writeClipboardTextUtf8(txt);
                        lastClipSeq = GetClipboardSequenceNumber();
                    }
                    break;
                }
                default:
                    break;
            }
        }
    });

    // 3. Clipboard monitor thread (Host -> Client)
    std::thread clipThread([&]() {
        while (running_.load() && sessionAlive.load()) {
            DWORD seq = GetClipboardSequenceNumber();
            if (seq != lastClipSeq) {
                lastClipSeq = seq;
                std::string txt;
                if (readClipboardTextUtf8(txt) && !txt.empty() && txt.size() <= 512 * 1024) {
                    bool changed = false;
                    {
                        std::lock_guard<std::mutex> lock(clipMutex);
                        if (txt != lastClipText) {
                            lastClipText = txt;
                            changed = true;
                        }
                    }
                    if (changed) {
                        client.sendPacket(PacketType::ClipboardText, txt.data(), static_cast<uint32_t>(txt.size()));
                    }
                }
            }
            Sleep(250);
        }
    });

    // 3b. High-quality audio loopback thread (Host -> Client)
    std::thread audioThread([&]() {
        HRESULT audioCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        AudioCapture audioCap;
        if (audioCap.init()) {
            std::vector<uint8_t> pcm;
            std::vector<uint8_t> pktBuf;
            while (running_.load() && sessionAlive.load()) {
                if (audioCap.readPcm(pcm) && !pcm.empty()) {
                    AudioFrameHeader hdr{};
                    hdr.sampleRate = audioCap.sampleRate();
                    hdr.channels = kAudioChannels;
                    hdr.bitsPerSample = kAudioBitsPerSample;

                    pktBuf.resize(sizeof(hdr) + pcm.size());
                    std::memcpy(pktBuf.data(), &hdr, sizeof(hdr));
                    std::memcpy(pktBuf.data() + sizeof(hdr), pcm.data(), pcm.size());

                    if (!client.sendPacket(PacketType::AudioFrame, pktBuf.data(), static_cast<uint32_t>(pktBuf.size()))) {
                        sessionAlive.store(false);
                        break;
                    }
                }
                Sleep(8);
            }
            audioCap.stop();
        }
        if (SUCCEEDED(audioCom)) {
            CoUninitialize();
        }
    });

    // 4. Screen capture & H.264 / JPEG-Delta encode loop
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    CapturedFrame frame;
    std::vector<uint8_t> prevBgra;
    uint16_t prevW = 0, prevH = 0;
    std::vector<uint8_t> jpeg;
    std::vector<uint8_t> h264Data;
    std::vector<uint8_t> packetBuf;
    bool sentFirst = false;

    H264Encoder h264Enc;
    uint16_t h264W = 0, h264H = 0;
    uint64_t frameIndex = 0;

    while (running_.load() && sessionAlive.load()) {
        int monReq = requestedMonitor.exchange(-1);
        if (monReq >= 0) {
            capture.setMonitor(static_cast<uint8_t>(monReq));
            std::lock_guard<std::mutex> lock(rectMutex);
            currentMonRect = capture.monitorRect();
            sentFirst = false;
            prevBgra.clear();
            h264Enc.shutdown();
        }

        const int fps = targetFps.load();
        const int frameBudgetMs = std::max(4, 1000 / std::max(15, fps));
        const float quality = static_cast<float>(jpegQuality.load()) / 100.0f;
        const bool wantH264 = useH264.load();

        auto frameStart = std::chrono::steady_clock::now();
        CaptureStatus st = capture.capture(frame, static_cast<uint32_t>(frameBudgetMs));

        if (st == CaptureStatus::Ok || (!sentFirst && !frame.bgra.empty())) {
            bool encodedH264 = false;
            if (wantH264) {
                if (!h264Enc.isReady() || h264W != frame.width || h264H != frame.height) {
                    if (h264Enc.init(frame.width, frame.height, 10000000, static_cast<uint32_t>(fps), preferredGpuIndex)) {
                        h264W = frame.width;
                        h264H = frame.height;
                    }
                }
                if (h264Enc.isReady() &&
                    h264Enc.encode(frame.bgra.data(), frame.width, frame.height, frameIndex * 166666ULL, h264Data)) {
                    ++frameIndex;
                    FramePayloadHeader hdr{};
                    hdr.width = frame.width;
                    hdr.height = frame.height;
                    hdr.timestampMs = nowMs();

                    packetBuf.resize(sizeof(hdr) + h264Data.size());
                    std::memcpy(packetBuf.data(), &hdr, sizeof(hdr));
                    std::memcpy(packetBuf.data() + sizeof(hdr), h264Data.data(), h264Data.size());
                    if (!client.sendPacket(PacketType::H264Frame, packetBuf.data(), static_cast<uint32_t>(packetBuf.size()))) {
                        sessionAlive.store(false);
                        break;
                    }
                    sentFirst = true;
                    encodedH264 = true;
                }
            }

            if (!encodedH264) {
                bool canDelta = sentFirst && prevW == frame.width && prevH == frame.height &&
                                prevBgra.size() == frame.bgra.size();
                uint16_t rx = 0, ry = 0, rw = frame.width, rh = frame.height;
                bool sendFull = !canDelta;

                if (canDelta) {
                    if (!computeDirtyRect(prevBgra, frame.bgra, frame.width, frame.height, rx, ry, rw, rh)) {
                        Sleep(2);
                        continue;
                    }
                    const uint64_t dirtyArea = static_cast<uint64_t>(rw) * rh;
                    const uint64_t fullArea = static_cast<uint64_t>(frame.width) * frame.height;
                    if (dirtyArea * 100 > fullArea * 55) {
                        sendFull = true;
                    }
                }

                if (sendFull) {
                    if (codec.encodeJpeg(frame.bgra.data(), frame.width, frame.height, quality, jpeg)) {
                        FramePayloadHeader hdr{};
                        hdr.width = frame.width;
                        hdr.height = frame.height;
                        hdr.timestampMs = nowMs();

                        packetBuf.resize(sizeof(hdr) + jpeg.size());
                        std::memcpy(packetBuf.data(), &hdr, sizeof(hdr));
                        std::memcpy(packetBuf.data() + sizeof(hdr), jpeg.data(), jpeg.size());

                        if (!client.sendPacket(PacketType::Frame, packetBuf.data(), static_cast<uint32_t>(packetBuf.size()))) {
                            sessionAlive.store(false);
                            break;
                        }
                        prevBgra.swap(frame.bgra);
                        prevW = frame.width;
                        prevH = frame.height;
                        sentFirst = true;
                    }
                } else {
                    if (codec.encodeJpegSubrect(frame.bgra.data(), frame.width, rx, ry, rw, rh, quality, jpeg)) {
                        FrameRectPayloadHeader hdr{};
                        hdr.x = rx;
                        hdr.y = ry;
                        hdr.width = rw;
                        hdr.height = rh;
                        hdr.fullWidth = frame.width;
                        hdr.fullHeight = frame.height;
                        hdr.timestampMs = nowMs();

                        packetBuf.resize(sizeof(hdr) + jpeg.size());
                        std::memcpy(packetBuf.data(), &hdr, sizeof(hdr));
                        std::memcpy(packetBuf.data() + sizeof(hdr), jpeg.data(), jpeg.size());

                        if (!client.sendPacket(PacketType::FrameRect, packetBuf.data(), static_cast<uint32_t>(packetBuf.size()))) {
                            sessionAlive.store(false);
                            break;
                        }
                        const size_t rectRow = static_cast<size_t>(rw) * 4;
                        for (uint16_t y = 0; y < rh; ++y) {
                            size_t off = (static_cast<size_t>(ry + y) * frame.width + rx) * 4;
                            std::memcpy(prevBgra.data() + off, frame.bgra.data() + off, rectRow);
                        }
                    }
                }
            }
        } else if (st == CaptureStatus::Error) {
            Sleep(100);
        }

        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - frameStart
        ).count();
        if (st != CaptureStatus::Ok && elapsed < frameBudgetMs) {
            Sleep(static_cast<DWORD>(frameBudgetMs - elapsed));
        }
    }

    sessionAlive.store(false);
    {
        std::lock_guard<std::mutex> lock(activeClientMutex_);
        activeClientPtr_ = nullptr;
    }
    client.close();
    if (recvThread.joinable()) recvThread.join();
    if (clipThread.joinable()) clipThread.join();
    if (audioThread.joinable()) audioThread.join();
    gamepad.shutdown();
    micPlayer.stop();
    h264Enc.shutdown();
    if (running_.load()) {
        // Return to system-awake-only when client disconnects
        SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
    }

    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }
}

} // namespace wave
