#include "java_skin.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <memory>
#include <nlohmann/json.hpp>
#include <utility>
#include <wincodec.h>
#include <wincrypt.h>
#include <winhttp.h>
#include <wrl/client.h>

namespace enderskull {
namespace {

using Json = nlohmann::json;
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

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

struct CloseHttp {
    void operator()(HINTERNET handle) const noexcept
    {
        WinHttpCloseHandle(handle);
    }
};
using HttpHandle = std::unique_ptr<void, CloseHttp>;

struct Reply {
    DWORD status = 0;
    std::string body;
};

class MojangHttp {
  public:
    explicit MojangHttp(std::stop_token stop) : stop_(stop)
    {
        session_.reset(WinHttpOpen(L"EnderSkull/0.4", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
        DWORD retries = 1;
        if (session_ &&
            (!WinHttpSetTimeouts(session_.get(), 2000, 2000, 2000, 2500) ||
             !WinHttpSetOption(session_.get(), WINHTTP_OPTION_CONNECT_RETRIES, &retries, sizeof(retries)))) {
            session_.reset();
        }
    }

    Reply get(const wchar_t *host, std::wstring path, DWORD limit) const
    {
        if (!session_ || !active()) {
            return {};
        }
        const HttpHandle connection(WinHttpConnect(session_.get(), host, INTERNET_DEFAULT_HTTPS_PORT, 0));
        if (!connection) {
            return {};
        }
        const HttpHandle request(WinHttpOpenRequest(connection.get(), L"GET", path.c_str(), nullptr,
                                                    WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                    WINHTTP_FLAG_SECURE));
        DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        DWORD disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
        DWORD max_headers = 16 * 1024;
        if (!request ||
            !WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect)) ||
            !WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)) ||
            !WinHttpSetOption(request.get(), WINHTTP_OPTION_MAX_RESPONSE_HEADER_SIZE, &max_headers,
                              sizeof(max_headers)) ||
            !WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0,
                                0, 0) ||
            !active() || !WinHttpReceiveResponse(request.get(), nullptr)) {
            return {};
        }

        Reply reply;
        DWORD status_size = sizeof(reply.status);
        if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &reply.status, &status_size,
                                 WINHTTP_NO_HEADER_INDEX)) {
            return {};
        }
        if (reply.status != 200) {
            return reply;
        }
        std::array<char, 4096> buffer{};
        while (active()) {
            const auto remaining = limit - static_cast<DWORD>(reply.body.size());
            DWORD received = 0;
            if (!WinHttpReadData(request.get(), buffer.data(),
                                 std::min(remaining + 1, static_cast<DWORD>(buffer.size())), &received) ||
                received > remaining) {
                return {};
            }
            if (received == 0) {
                return reply;
            }
            reply.body.append(buffer.data(), received);
        }
        return {};
    }

  private:
    [[nodiscard]] bool active() const
    {
        return !stop_.stop_requested() && Clock::now() < deadline_;
    }

    std::stop_token stop_;
    Clock::time_point deadline_ = Clock::now() + 10s;
    HttpHandle session_;
};

struct ComApartment {
    HRESULT status = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~ComApartment()
    {
        if (SUCCEEDED(status)) {
            CoUninitialize();
        }
    }
};

int pngDimension(std::string_view bytes)
{
    unsigned result = 0;
    for (const auto byte : bytes) {
        result = (result << 8) | static_cast<unsigned char>(byte);
    }
    return result <= 64 ? static_cast<int>(result) : 0;
}

std::wstring wideAscii(std::string_view text)
{
    return {text.begin(), text.end()};
}

bool missing(const Reply &reply)
{
    return reply.status == 204 || reply.status == 404;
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

std::optional<std::string> javaProfileTexture(std::string_view json)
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
                return parseTextureHash(stringField(*skin, "url"), false);
            }
        }
        break;
    }
    return std::nullopt;
}

std::optional<Texture> decodeJavaSkin(std::string_view png)
{
    constexpr std::string_view header("\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16);
    if (png.size() < 33 || png.size() > kPngLimit || !png.starts_with(header)) {
        return std::nullopt;
    }
    const auto width = pngDimension(png.substr(16, 4));
    const auto height = pngDimension(png.substr(20, 4));
    if (width != 64 || (height != 32 && height != 64)) {
        return std::nullopt;
    }

    const ComApartment com;
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    if ((FAILED(com.status) && com.status != RPC_E_CHANGED_MODE) ||
        FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(factory.GetAddressOf()))) ||
        FAILED(factory->CreateStream(stream.GetAddressOf())) ||
        FAILED(stream->InitializeFromMemory(reinterpret_cast<BYTE *>(const_cast<char *>(png.data())),
                                            static_cast<DWORD>(png.size()))) ||
        FAILED(CoCreateInstance(CLSID_WICPngDecoder, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(decoder.GetAddressOf()))) ||
        FAILED(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand)) ||
        FAILED(decoder->GetFrame(0, frame.GetAddressOf())) ||
        FAILED(factory->CreateFormatConverter(converter.GetAddressOf())) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
                                     nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return std::nullopt;
    }

    constexpr UINT stride = 64 * 4;
    const auto size = stride * static_cast<UINT>(height);
    std::string rgba(size, '\0');
    UINT decoded_width = 0;
    UINT decoded_height = 0;
    if (FAILED(converter->GetSize(&decoded_width, &decoded_height)) || decoded_width != 64 ||
        decoded_height != static_cast<UINT>(height) ||
        FAILED(converter->CopyPixels(nullptr, stride, size, reinterpret_cast<BYTE *>(rgba.data())))) {
        return std::nullopt;
    }
    return captureTexture(rgba, width, height, 4);
}

JavaResult loadJavaSkin(const JavaKey &key, std::stop_token stop)
{
    const auto normalized = makeJavaKey(key.source, key.value);
    if (!normalized) {
        return JavaError::Unavailable;
    }

    const MojangHttp http(stop);
    std::string name;
    auto hash = normalized->value;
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
        hash = std::move(*skin);
    }

    const auto image = http.get(L"textures.minecraft.net", L"/texture/" + wideAscii(hash), kPngLimit);
    if (missing(image)) {
        return JavaError::MissingTexture;
    }
    if (image.status != 200 || stop.stop_requested()) {
        return JavaError::Unavailable;
    }
    auto skin = decodeJavaSkin(image.body);
    return skin ? JavaResult{JavaSkin{std::move(name), std::move(*skin)}} : JavaError::InvalidTexture;
}

}  // namespace enderskull
