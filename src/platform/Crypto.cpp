#include "platform/Crypto.h"

#include <limits>
#include <stdexcept>

#ifdef _WIN32
#include <Windows.h>
#include <bcrypt.h>
#else
#include <openssl/evp.h>
#include <openssl/rand.h>
#endif

namespace enderskull {

std::string sha256(std::string_view bytes)
{
    std::array<unsigned char, 32> digest{};
#ifdef _WIN32
    if (bytes.size() > std::numeric_limits<ULONG>::max() ||
        BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                   reinterpret_cast<PUCHAR>(const_cast<char *>(bytes.data())),
                   static_cast<ULONG>(bytes.size()), digest.data(), static_cast<ULONG>(digest.size())) < 0) {
#else
    if (EVP_Digest(bytes.data(), bytes.size(), digest.data(), nullptr, EVP_sha256(), nullptr) != 1) {
#endif
        throw std::runtime_error("SHA-256 failed");
    }

    constexpr std::string_view digits = "0123456789abcdef";
    std::string hex;
    hex.reserve(digest.size() * 2);
    for (const auto byte : digest) {
        hex.push_back(digits[byte >> 4]);
        hex.push_back(digits[byte & 0x0f]);
    }
    return hex;
}

std::array<std::uint8_t, 16> randomActorUuid()
{
    std::array<std::uint8_t, 16> uuid{};
#ifdef _WIN32
    if (BCryptGenRandom(nullptr, uuid.data(), static_cast<ULONG>(uuid.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
#else
    if (RAND_bytes(uuid.data(), static_cast<int>(uuid.size())) != 1) {
#endif
        throw std::runtime_error("Actor UUID random generation failed");
    }
    uuid[6] = static_cast<std::uint8_t>((uuid[6] & 0x0fU) | 0x40U);
    uuid[8] = static_cast<std::uint8_t>((uuid[8] & 0x3fU) | 0x80U);
    return uuid;
}

}  // namespace enderskull
