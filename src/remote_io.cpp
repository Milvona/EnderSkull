#include "remote_io.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <utility>
#include <wincodec.h>
#include <winhttp.h>
#include <wrl/client.h>

namespace enderskull {
namespace {

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

struct ComApartment {
    HRESULT status = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~ComApartment()
    {
        if (SUCCEEDED(status)) {
            CoUninitialize();
        }
    }
};

int pngDimension(std::string_view bytes, int limit)
{
    unsigned result = 0;
    for (const auto byte : bytes) {
        result = (result << 8) | static_cast<unsigned char>(byte);
    }
    return result <= static_cast<unsigned>(limit) ? static_cast<int>(result) : 0;
}

}  // namespace

void Https::Close::operator()(void *handle) const noexcept
{
    WinHttpCloseHandle(handle);
}

Https::Https(std::stop_token stop, std::chrono::seconds budget)
    : stop_(stop), deadline_(Clock::now() + budget)
{
    session_.reset(WinHttpOpen(L"EnderSkull", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                               WINHTTP_NO_PROXY_BYPASS, 0));
    DWORD retries = 1;
    if (session_ &&
        (!WinHttpSetTimeouts(session_.get(), 2000, 2000, 2000, 2500) ||
         !WinHttpSetOption(session_.get(), WINHTTP_OPTION_CONNECT_RETRIES, &retries, sizeof(retries)))) {
        session_.reset();
    }
}

HttpReply Https::get(const wchar_t *host, const std::wstring &path, unsigned long limit, int receive_ms) const
{
    if (!session_ || !active()) {
        return {};
    }
    const std::unique_ptr<void, Close> connection(
        WinHttpConnect(session_.get(), host, INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connection) {
        return {};
    }
    const std::unique_ptr<void, Close> request(
        WinHttpOpenRequest(connection.get(), L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                           WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    DWORD disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    DWORD max_headers = 16 * 1024;
    if (!request || !WinHttpSetTimeouts(request.get(), 2000, 2000, 2000, receive_ms) ||
        !WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect)) ||
        !WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)) ||
        !WinHttpSetOption(request.get(), WINHTTP_OPTION_MAX_RESPONSE_HEADER_SIZE, &max_headers,
                          sizeof(max_headers)) ||
        !WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0,
                            0) ||
        !active() || !WinHttpReceiveResponse(request.get(), nullptr)) {
        return {};
    }

    HttpReply reply;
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

bool Https::active() const
{
    return !stop_.stop_requested() && Clock::now() < deadline_;
}

std::optional<RgbaImage> decodePng(std::string_view png, int limit, int exact_width, int height_a,
                                   int height_b)
{
    constexpr std::string_view header("\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16);
    if (png.size() < 33 || png.size() > 1024 * 1024 || !png.starts_with(header)) {
        return std::nullopt;
    }
    const auto width = pngDimension(png.substr(16, 4), limit);
    const auto height = pngDimension(png.substr(20, 4), limit);
    if (width == 0 || height == 0 ||
        (exact_width && (width != exact_width || (height != height_a && height != height_b)))) {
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

    const auto stride = static_cast<UINT>(width) * 4;
    const auto size = stride * static_cast<UINT>(height);
    std::string rgba(size, '\0');
    UINT decoded_width = 0;
    UINT decoded_height = 0;
    if (FAILED(converter->GetSize(&decoded_width, &decoded_height)) ||
        decoded_width != static_cast<UINT>(width) || decoded_height != static_cast<UINT>(height) ||
        FAILED(converter->CopyPixels(nullptr, stride, size, reinterpret_cast<BYTE *>(rgba.data())))) {
        return std::nullopt;
    }
    return RgbaImage{width, height, std::move(rgba)};
}

std::optional<RgbaImage> decodePng(std::string_view png, int max_dimension)
{
    return decodePng(png, max_dimension, 0, 0, 0);
}

}  // namespace enderskull
