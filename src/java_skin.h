#pragma once

#include "head.h"

#include <stop_token>
#include <variant>

namespace enderskull {

enum class JavaSource {
    Player,
    Texture
};

struct JavaKey {
    JavaSource source;
    std::string value;

    auto operator<=>(const JavaKey &) const = default;
};

enum class JavaError {
    UnknownPlayer,
    NoSkin,
    MissingTexture,
    InvalidTexture,
    Unavailable
};

struct JavaSkin {
    std::string player_name;  // Empty for a texture URL/hash.
    Texture texture;
};

using JavaResult = std::variant<JavaSkin, JavaError>;

[[nodiscard]] std::optional<JavaKey> makeJavaKey(JavaSource source, std::string_view value);
[[nodiscard]] std::optional<std::string> javaProfileTexture(std::string_view json);
[[nodiscard]] std::optional<Texture> decodeJavaSkin(std::string_view png);
[[nodiscard]] JavaResult loadJavaSkin(const JavaKey &key, std::stop_token stop = {});

}  // namespace enderskull
