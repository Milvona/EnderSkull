#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace enderskull {

[[nodiscard]] std::string sha256(std::string_view bytes);
[[nodiscard]] std::array<std::uint8_t, 16> randomActorUuid();

}  // namespace enderskull
