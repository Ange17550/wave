#include "crypto.hpp"

#include <cstring>

namespace wave {

SessionCipher::~SessionCipher() {
    cleanup();
}

void SessionCipher::cleanup() {
    if (keyHandle_) {
        BCryptDestroyKey(keyHandle_);
        keyHandle_ = nullptr;
    }
    if (algHandle_) {
        BCryptCloseAlgorithmProvider(algHandle_, 0);
        algHandle_ = nullptr;
    }
    enabled_ = false;
}

void SessionCipher::generateRandomBytes(uint8_t* dst, size_t len) {
    if (BCryptGenRandom(nullptr, dst, static_cast<ULONG>(len), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        for (size_t i = 0; i < len; ++i) {
            dst[i] = static_cast<uint8_t>(GetTickCount64() >> ((i % 8) * 8));
        }
    }
}

bool SessionCipher::initFromHandshake(const std::string& pin, const uint8_t clientNonce[16], const uint8_t serverNonce[16]) {
    cleanup();

    BCRYPT_ALG_HANDLE shaAlg = nullptr;
    if (BCryptOpenAlgorithmProvider(&shaAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
        return false;
    }

    BCRYPT_HASH_HANDLE hashHandle = nullptr;
    uint8_t key[32]{};
    bool ok = false;

    if (BCryptCreateHash(shaAlg, &hashHandle, nullptr, 0, nullptr, 0, 0) == 0) {
        const char* prefix = "WAVE-AES256-GCM:";
        BCryptHashData(hashHandle, reinterpret_cast<PUCHAR>(const_cast<char*>(prefix)), static_cast<ULONG>(std::strlen(prefix)), 0);
        if (!pin.empty()) {
            BCryptHashData(hashHandle, reinterpret_cast<PUCHAR>(const_cast<char*>(pin.data())), static_cast<ULONG>(pin.size()), 0);
        }
        BCryptHashData(hashHandle, const_cast<PUCHAR>(clientNonce), 16, 0);
        BCryptHashData(hashHandle, const_cast<PUCHAR>(serverNonce), 16, 0);
        if (BCryptFinishHash(hashHandle, key, sizeof(key), 0) == 0) {
            ok = true;
        }
        BCryptDestroyHash(hashHandle);
    }
    BCryptCloseAlgorithmProvider(shaAlg, 0);
    if (!ok) return false;

    if (BCryptOpenAlgorithmProvider(&algHandle_, BCRYPT_AES_ALGORITHM, nullptr, 0) != 0) {
        cleanup();
        return false;
    }
    if (BCryptSetProperty(algHandle_, BCRYPT_CHAINING_MODE,
                          reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                          sizeof(BCRYPT_CHAIN_MODE_GCM), 0) != 0) {
        cleanup();
        return false;
    }
    if (BCryptGenerateSymmetricKey(algHandle_, &keyHandle_, nullptr, 0, key, sizeof(key), 0) != 0) {
        cleanup();
        return false;
    }

    std::memcpy(baseSalt_, clientNonce, 4);
    enabled_ = true;
    return true;
}

bool SessionCipher::encrypt(const uint8_t* plain, size_t plainLen, std::vector<uint8_t>& outPacket, uint64_t seq) {
    if (!enabled_ || !keyHandle_) return false;

    uint8_t nonce[12]{};
    std::memcpy(nonce, baseSalt_, 4);
    std::memcpy(nonce + 4, &seq, 8);

    uint8_t tag[16]{};
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
    BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
    authInfo.pbNonce = nonce;
    authInfo.cbNonce = sizeof(nonce);
    authInfo.pbTag = tag;
    authInfo.cbTag = sizeof(tag);

    outPacket.resize(12 + 16 + plainLen);
    std::memcpy(outPacket.data(), nonce, 12);

    ULONG outBytes = 0;
    NTSTATUS status = BCryptEncrypt(
        keyHandle_,
        const_cast<PUCHAR>(plain),
        static_cast<ULONG>(plainLen),
        &authInfo,
        nullptr, 0,
        outPacket.data() + 28,
        static_cast<ULONG>(plainLen),
        &outBytes,
        0
    );
    if (status != 0) {
        return false;
    }
    std::memcpy(outPacket.data() + 12, tag, 16);
    outPacket.resize(28 + outBytes);
    return true;
}

bool SessionCipher::decrypt(const uint8_t* enc, size_t encLen, std::vector<uint8_t>& outPlain) {
    if (!enabled_ || !keyHandle_ || encLen < 28) return false;

    uint8_t nonce[12]{};
    uint8_t tag[16]{};
    std::memcpy(nonce, enc, 12);
    std::memcpy(tag, enc + 12, 16);

    const size_t cipherLen = encLen - 28;
    outPlain.resize(cipherLen);

    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
    BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
    authInfo.pbNonce = nonce;
    authInfo.cbNonce = sizeof(nonce);
    authInfo.pbTag = tag;
    authInfo.cbTag = sizeof(tag);

    ULONG outBytes = 0;
    NTSTATUS status = BCryptDecrypt(
        keyHandle_,
        const_cast<PUCHAR>(enc + 28),
        static_cast<ULONG>(cipherLen),
        &authInfo,
        nullptr, 0,
        outPlain.data(),
        static_cast<ULONG>(cipherLen),
        &outBytes,
        0
    );
    if (status != 0) {
        return false;
    }
    outPlain.resize(outBytes);
    return true;
}

} // namespace wave
