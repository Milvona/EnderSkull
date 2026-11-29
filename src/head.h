#pragma once

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace enderskull {

using ActorId = std::int64_t;
using ActorUuid = std::array<std::uint8_t, 16>;
inline constexpr float kPlacedHeadScale = 1.08F;
inline constexpr float kAnimatedPersonaScale = 0.002F;

struct BlockPos {
    int x;
    int y;
    int z;

    auto operator<=>(const BlockPos &) const = default;
};

struct ChunkPos {
    int x;
    int z;

    auto operator<=>(const ChunkPos &) const = default;
};

[[nodiscard]] constexpr ChunkPos chunkPosition(BlockPos pos) noexcept
{
    return {pos.x >> 4, pos.z >> 4};
}

struct Point {
    float x;
    float y;
    float z;
};

struct Facing {
    float yaw;
    int dx;
    int dz;

    bool operator==(const Facing &) const = default;
};

struct Head {
    std::string skin_key;
    Facing facing;

    bool operator==(const Head &) const = default;
};

struct Texture {
    std::string key;
    std::string rgba;
};

[[nodiscard]] Facing headFacing(float player_yaw, int dx, int dz);
[[nodiscard]] Point modelPosition(BlockPos pos, Facing facing);
[[nodiscard]] Point personaPosition(BlockPos pos, Facing facing);
[[nodiscard]] Point animatedPersonaPosition(BlockPos pos, Facing facing);
[[nodiscard]] int textureWidth(std::size_t byte_count) noexcept;
[[nodiscard]] std::optional<Texture> captureTexture(std::string_view rgba, int width, int height, int depth);
[[nodiscard]] std::string sha256(std::string_view bytes);
[[nodiscard]] ActorUuid randomActorUuid();

}  // namespace enderskull
