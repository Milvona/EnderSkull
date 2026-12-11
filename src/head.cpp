#include "head.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

#ifdef _WIN32
#include <Windows.h>
#include <bcrypt.h>
#else
#include <openssl/evp.h>
#include <openssl/rand.h>
#endif

namespace enderskull {
namespace {

constexpr std::size_t kChannels = 4;
constexpr int kStandardWidth = 64;
constexpr int kHdWidth = 128;

void expandLegacySkin(std::string &rgba)
{
    struct Face {
        int src_x, src_y, dst_x, dst_y, height;
    };
    // Mirror each right limb face into the corresponding modern left limb UV.
    constexpr Face faces[]{
        {4, 16, 20, 48, 4},   {8, 16, 24, 48, 4},   {0, 20, 24, 52, 12},  {4, 20, 20, 52, 12},
        {8, 20, 16, 52, 12},  {12, 20, 28, 52, 12}, {44, 16, 36, 48, 4},  {48, 16, 40, 48, 4},
        {40, 20, 40, 52, 12}, {44, 20, 36, 52, 12}, {48, 20, 32, 52, 12}, {52, 20, 44, 52, 12},
    };
    auto pixel = [&rgba](int x, int y) { return rgba.data() + (y * kStandardWidth + x) * kChannels; };
    for (const auto &face : faces) {
        for (int y = 0; y < face.height; ++y) {
            for (int x = 0; x < 4; ++x) {
                std::copy_n(pixel(face.src_x + 3 - x, face.src_y + y), kChannels,
                            pixel(face.dst_x + x, face.dst_y + y));
            }
        }
    }
}

}  // namespace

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

bool isClassicSkinKey(std::string_view key) noexcept
{
    return key.size() == 64 && key.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

std::string classicSkinKey(std::string_view rgba, bool slim)
{
    std::string identity = "enderskull:classic:v1:";
    identity.push_back(slim ? '\x01' : '\0');
    identity.append(rgba);
    return sha256(identity);
}

std::optional<Texture> captureTexture(const std::string_view rgba, const int width, const int height,
                                      const int depth, bool slim)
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
    const auto atlas_size = row_bytes * static_cast<std::size_t>(width);
    std::string pixels(rgba.substr(0, row_bytes * static_cast<std::size_t>(width / 4)));
    pixels.resize(atlas_size, '\0');

    std::string full(rgba);
    if (height != width) {
        full.resize(atlas_size, '\0');
        expandLegacySkin(full);
        slim = false;
    }
    auto key = classicSkinKey(full, slim);
    return Texture{std::move(key), std::move(pixels), ClassicSkin{std::move(full), slim}};
}

ActorUuid randomActorUuid()
{
    ActorUuid uuid{};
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
