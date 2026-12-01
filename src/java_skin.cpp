#include "java_skin.h"

#include "remote_io.h"

#include <Windows.h>
#include <algorithm>
#include <nlohmann/json.hpp>
#include <utility>
#include <wincrypt.h>

namespace enderskull {
namespace {

using Json = nlohmann::json;

constexpr DWORD kJsonLimit = 16 * 1024;
constexpr DWORD kPngLimit = 128 * 1024;
constexpr std::string_view kTexturePath = "textures.minecraft.net/texture/";

bool isLetter(char ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

bool isDigit(char ch)
{
    return ch >= '0' && ch <= '9';
}

char lowerAscii(char ch)
{
    return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + ('a' - 'A')) : ch;
}

bool isHex(std::string_view value)
{
    return std::ranges::all_of(
        value, [](char ch) { return isDigit(ch) || (lowerAscii(ch) >= 'a' && lowerAscii(ch) <= 'f'); });
}

std::optional<std::string> parseTextureHash(std::string_view value, bool allow_bare)
{
    const std::size_t scheme = value.starts_with("https://") ? 8 : value.starts_with("http://") ? 7 : 0;
    if (scheme != 0) {
        value.remove_prefix(scheme);
        if (!value.starts_with(kTexturePath)) {
            return std::nullopt;
        }
        value.remove_prefix(kTexturePath.size());
    }
    else if (!allow_bare) {
        return std::nullopt;
    }
    if (value.size() < 32 || value.size() > 64 || !isHex(value)) {
        return std::nullopt;
    }
    std::string normalized(value);
    std::ranges::transform(normalized, normalized.begin(), lowerAscii);
    return normalized;
}

std::string_view stringField(const Json &json, std::string_view key)
{
    const auto entry = json.find(key);
    if (entry != json.end() && entry->is_string()) {
        return entry->get_ref<const std::string &>();
    }
    return {};
}

std::string decodeBase64(std::string_view encoded)
{
    if (encoded.empty() || encoded.size() > kJsonLimit || encoded.size() % 4 != 0) {
        return {};
    }
    const auto size = static_cast<DWORD>(encoded.size());
    constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT;
    DWORD bytes = 0;
    if (!CryptStringToBinaryA(encoded.data(), size, flags, nullptr, &bytes, nullptr, nullptr) || bytes == 0) {
        return {};
    }
    std::string decoded(bytes, '\0');
    if (!CryptStringToBinaryA(encoded.data(), size, flags, reinterpret_cast<BYTE *>(decoded.data()), &bytes,
                              nullptr, nullptr)) {
        return {};
    }
    decoded.resize(bytes);
    return decoded;
}

std::wstring wideAscii(std::string_view text)
{
    return {text.begin(), text.end()};
}

bool missing(const HttpReply &reply)
{
    return reply.status == 204 || reply.status == 404;
}

void clearLegacyOpaqueHat(RgbaImage &image)
{
    if (image.width != 64 || image.height != 32) {
        return;
    }
    const auto alpha = [&](std::size_t x, std::size_t y) -> char & {
        return image.rgba[(y * 64 + x) * 4 + 3];
    };
    // Java's legacy transparency check treats an entirely opaque right half as an absent hat.
    for (std::size_t y = 0; y < 32; ++y) {
        for (std::size_t x = 32; x < 64; ++x) {
            if (static_cast<unsigned char>(alpha(x, y)) < 128) {
                return;
            }
        }
    }
    // Clear only the hat's UVs; the lower part of that half holds base arm texels.
    for (std::size_t y = 0; y < 16; ++y) {
        for (std::size_t x = 32; x < 64; ++x) {
            alpha(x, y) = '\0';
        }
    }
}

}  // namespace

std::optional<JavaKey> makeJavaKey(JavaSource source, std::string_view value)
{
    if (source == JavaSource::Texture) {
        auto hash = parseTextureHash(value, true);
        if (!hash) {
            return std::nullopt;
        }
        return JavaKey{source, std::move(*hash)};
    }
    if (value.empty() || value.size() > 16 ||
        !std::ranges::all_of(value, [](char ch) { return isLetter(ch) || isDigit(ch) || ch == '_'; })) {
        return std::nullopt;
    }
    std::string name(value);
    std::ranges::transform(name, name.begin(), lowerAscii);
    return JavaKey{source, std::move(name)};
}

std::optional<JavaProfileSkin> javaProfileTexture(std::string_view json)
{
    const auto profile = Json::parse(json, nullptr, false);
    const auto properties = profile.find("properties");
    if (properties == profile.end() || !properties->is_array()) {
        return std::nullopt;
    }
    for (const auto &property : *properties) {
        if (stringField(property, "name") != "textures") {
            continue;
        }
        const auto payload = Json::parse(decodeBase64(stringField(property, "value")), nullptr, false);
        const auto textures = payload.find("textures");
        if (textures != payload.end()) {
            const auto skin = textures->find("SKIN");
            if (skin != textures->end()) {
                if (auto hash = parseTextureHash(stringField(*skin, "url"), false)) {
                    const auto metadata = skin->find("metadata");
                    const bool slim = metadata != skin->end() && stringField(*metadata, "model") == "slim";
                    return JavaProfileSkin{std::move(*hash), slim};
                }
            }
        }
        break;
    }
    return std::nullopt;
}

std::optional<Texture> decodeJavaSkin(std::string_view png, bool slim)
{
    if (png.size() > kPngLimit) {
        return std::nullopt;
    }
    auto image = decodePng(png, 64, 64, 32, 64);
    if (!image) {
        return std::nullopt;
    }
    clearLegacyOpaqueHat(*image);
    return captureTexture(image->rgba, image->width, image->height, 4, slim);
}

JavaResult loadJavaSkin(const JavaKey &key, std::stop_token stop)
{
    const auto normalized = makeJavaKey(key.source, key.value);
    if (!normalized) {
        return JavaError::Unavailable;
    }

    const Https http(stop);
    std::string name;
    auto hash = normalized->value;
    bool slim = false;
    if (key.source == JavaSource::Player) {
        const auto lookup =
            http.get(L"api.minecraftservices.com",
                     L"/minecraft/profile/lookup/name/" + wideAscii(normalized->value), kJsonLimit);
        if (missing(lookup)) {
            return JavaError::UnknownPlayer;
        }
        if (lookup.status != 200) {
            return JavaError::Unavailable;
        }
        const auto profile = Json::parse(lookup.body, nullptr, false);
        const auto id = stringField(profile, "id");
        name = stringField(profile, "name");
        const auto canonical = makeJavaKey(JavaSource::Player, name);
        if (id.size() != 32 || !isHex(id) || canonical != normalized) {
            return JavaError::Unavailable;
        }
        const auto session =
            http.get(L"sessionserver.mojang.com", L"/session/minecraft/profile/" + wideAscii(id), kJsonLimit);
        if (session.status != 200) {
            return missing(session) ? JavaError::UnknownPlayer : JavaError::Unavailable;
        }
        auto skin = javaProfileTexture(session.body);
        if (!skin) {
            return JavaError::NoSkin;
        }
        hash = std::move(skin->hash);
        slim = skin->slim;
    }

    const auto image = http.get(L"textures.minecraft.net", L"/texture/" + wideAscii(hash), kPngLimit);
    if (missing(image)) {
        return JavaError::MissingTexture;
    }
    if (image.status != 200 || stop.stop_requested()) {
        return JavaError::Unavailable;
    }
    auto skin = decodeJavaSkin(image.body, slim);
    return skin ? JavaResult{JavaSkin{std::move(name), std::move(*skin)}} : JavaError::InvalidTexture;
}

}  // namespace enderskull
