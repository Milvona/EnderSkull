#include "head.h"

#include <Windows.h>
#include <algorithm>
#include <bcrypt.h>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace enderskull {
namespace {

constexpr std::size_t kChannels = 4;
constexpr int kStandardWidth = 64;
constexpr int kHdWidth = 128;

}  // namespace

std::string sha256(std::string_view bytes)
{
    std::array<unsigned char, 32> digest{};
    const auto status = BCryptHash(
        BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char *>(bytes.data())),
        static_cast<ULONG>(bytes.size()), digest.data(), static_cast<ULONG>(digest.size()));
    if (status < 0) {
        throw std::runtime_error("BCryptHash(SHA-256) failed");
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

Facing headFacing(const float player_yaw, const int dx, const int dz)
{
    if (dx == 0 && (dz == 1 || dz == -1)) {
        return {dz == 1 ? 0.0F : 180.0F, dx, dz};
    }
    if (dz == 0 && (dx == 1 || dx == -1)) {
        return {dx == 1 ? 270.0F : 90.0F, dx, dz};
    }
    constexpr float step = 22.5F;
    const float snapped = std::floor(player_yaw / step + 0.5F) * step + 180.0F;
    const float wrapped = std::fmod(snapped, 360.0F);
    return {wrapped < 0.0F ? wrapped + 360.0F : wrapped, 0, 0};
}

Point modelPosition(const BlockPos pos, const Facing facing)
{
    constexpr float center = 0.5F;
    constexpr float wall_inset = 0.24F;
    constexpr float wall_lift = 0.25F;
    // AddPlayer uses the model origin here. The eye offset belongs to MovePlayer.
    constexpr float floor_inset = 0.01F;
    const bool wall_mounted = facing.dx != 0 || facing.dz != 0;
    return {
        static_cast<float>(pos.x) + center - wall_inset * static_cast<float>(facing.dx),
        static_cast<float>(pos.y) - floor_inset + (wall_mounted ? wall_lift : 0.0F),
        static_cast<float>(pos.z) + center - wall_inset * static_cast<float>(facing.dz),
    };
}

Point personaPosition(BlockPos pos, Facing facing)
{
    auto origin = modelPosition(pos, facing);
    // The pack aligns the visible head. Do not sink the actor into the support block's darkness.
    origin.y = std::max(origin.y, static_cast<float>(pos.y) + 1.0F / 64.0F);
    return origin;
}

Point animatedPersonaPosition(BlockPos pos, Facing facing)
{
    constexpr float wall_inset = 0.25F;
    constexpr float wall_lift = 15.0F / 64.0F;
    const bool wall = facing.dx != 0 || facing.dz != 0;
    return {static_cast<float>(pos.x) + 0.5F - wall_inset * static_cast<float>(facing.dx),
            static_cast<float>(pos.y) + (wall ? wall_lift : 0.0F),
            static_cast<float>(pos.z) + 0.5F - wall_inset * static_cast<float>(facing.dz)};
}

int textureWidth(const std::size_t byte_count) noexcept
{
    switch (byte_count) {
    case kStandardWidth * kStandardWidth * kChannels:
        return kStandardWidth;
    case kHdWidth * kHdWidth * kChannels:
        return kHdWidth;
    default:
        return 0;
    }
}

std::optional<Texture> captureTexture(const std::string_view rgba, const int width, const int height,
                                      const int depth)
{
    const bool standard =
        width == kStandardWidth && (height == kStandardWidth || height == kStandardWidth / 2);
    const bool hd = width == kHdWidth && height == kHdWidth;
    if (depth != static_cast<int>(kChannels) || (!standard && !hd)) {
        return std::nullopt;
    }

    const auto row_bytes = static_cast<std::size_t>(width) * kChannels;
    if (rgba.size() != row_bytes * static_cast<std::size_t>(height)) {
        return std::nullopt;
    }
    // Keep just the standard head and hat UV rows; the rest of the model is not used.
    std::string pixels(rgba.substr(0, row_bytes * static_cast<std::size_t>(width / 4)));
    pixels.resize(row_bytes * static_cast<std::size_t>(width), '\0');
    auto key = sha256(pixels);
    return Texture{std::move(key), std::move(pixels)};
}

ActorUuid randomActorUuid()
{
    ActorUuid uuid{};
    const auto status = BCryptGenRandom(nullptr, uuid.data(), static_cast<ULONG>(uuid.size()),
                                        BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (status < 0) {
        throw std::runtime_error("BCryptGenRandom failed");
    }
    uuid[6] = static_cast<std::uint8_t>((uuid[6] & 0x0fU) | 0x40U);
    uuid[8] = static_cast<std::uint8_t>((uuid[8] & 0x3fU) | 0x80U);
    return uuid;
}

}  // namespace enderskull
