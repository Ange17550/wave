#pragma once

#include <windows.h>
#include <bcrypt.h>
#include <cstdint>
#include <string>
#include <vector>

namespace wave {

class SessionCipher {
public:
    SessionCipher() = default;
    ~SessionCipher();

    SessionCipher(const SessionCipher&) = delete;
    SessionCipher& operator=(const SessionCipher&) = delete;

    static void generateRandomBytes(uint8_t* dst, size_t len);

    bool initFromHandshake(const std::string& pin, const uint8_t clientNonce[16], const uint8_t serverNonce[16]);
    bool enabled() const { return enabled_; }

    // Output format: [12-byte nonce][16-byte tag][ciphertext]
    bool encrypt(const uint8_t* plain, size_t plainLen, std::vector<uint8_t>& outPacket, uint64_t seq);
    bool decrypt(const uint8_t* enc, size_t encLen, std::vector<uint8_t>& outPlain);

private:
    void cleanup();

    BCRYPT_ALG_HANDLE algHandle_ = nullptr;
    BCRYPT_KEY_HANDLE keyHandle_ = nullptr;
    uint8_t baseSalt_[4]{};
    bool enabled_ = false;
};

} // namespace wave
