#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace enderskull {

inline constexpr std::size_t kMaxBedrockGlb = 1024 * 1024;
inline constexpr int kModelAtlasSize = 128;
inline constexpr std::size_t kModelRgbaSize = kModelAtlasSize * kModelAtlasSize * 4;
inline constexpr std::size_t kMaxModelGeometry = 48 * 1024;

struct HeadModel {
    std::string geometry;
    std::string rgba;
};

[[nodiscard]] constexpr bool isModelKey(std::string_view key) noexcept
{
    return key.starts_with("model-") && key.size() == 6 + 64;
}

// Converts the cuboid and plane surfaces of the published head subtree, not a rendered thumbnail.
[[nodiscard]] std::optional<HeadModel> decodeBedrockGlb(std::string_view glb);

}  // namespace enderskull
