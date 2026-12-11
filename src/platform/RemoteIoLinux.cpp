#include "platform/RemoteIo.h"

#include <algorithm>
#include <cstring>
#include <curl/curl.h>
#include <png.h>
#include <utility>
#include <vector>

namespace enderskull {
namespace {

using Clock = std::chrono::steady_clock;
constexpr std::size_t kHeaderLimit = 16 * 1024;

struct CurlGlobal {
    CURLcode status = curl_global_init(CURL_GLOBAL_DEFAULT);
    ~CurlGlobal()
    {
        if (status == CURLE_OK) {
            curl_global_cleanup();
        }
    }
};

struct Transfer {
    std::stop_token stop;
    std::size_t limit;
    std::size_t headers = 0;
    std::string body{};
};

// libcurl passes a byte size of 1 for both header and body callbacks.
std::size_t countHeader(char *, std::size_t, std::size_t count, void *context) noexcept
{
    auto &transfer = *static_cast<Transfer *>(context);
    if (count > kHeaderLimit - transfer.headers) {
        return 0;
    }
    transfer.headers += count;
    return count;
}

std::size_t writeBody(char *data, std::size_t, std::size_t count, void *context) noexcept
{
    auto &transfer = *static_cast<Transfer *>(context);
    if (transfer.stop.stop_requested() || count > transfer.limit - transfer.body.size()) {
        return 0;
    }
    try {
        transfer.body.append(data, count);
        return count;
    }
    catch (...) {
        return 0;
    }
}

int progress(void *context, curl_off_t, curl_off_t, curl_off_t, curl_off_t) noexcept
{
    return static_cast<Transfer *>(context)->stop.stop_requested() ? 1 : 0;
}

void readBytes(png_structp decoder, png_bytep output, png_size_t size)
{
    auto &input = *static_cast<std::string_view *>(png_get_io_ptr(decoder));
    if (size > input.size()) {
        png_error(decoder, "Truncated PNG");
    }
    std::memcpy(output, input.data(), size);
    input.remove_prefix(size);
}

bool readPixels(png_structp decoder, png_infop info, std::string_view input, png_bytepp rows, int width,
                int height)
{
    // Own all nontrivial C++ objects in the caller, outside libpng's longjmp boundary.
    if (setjmp(png_jmpbuf(decoder))) {
        return false;
    }
    png_set_read_fn(decoder, &input, readBytes);
    png_set_user_limits(decoder, width, height);
    png_set_chunk_malloc_max(decoder, 1024 * 1024);
    png_read_info(decoder, info);
    const auto color = png_get_color_type(decoder, info);
    const bool transparent = (color & PNG_COLOR_MASK_ALPHA) || png_get_valid(decoder, info, PNG_INFO_tRNS);
    // Import texture samples, not display colors: keep RGB even for transparent pixels and don't apply gamma.
    png_set_expand(decoder);
    if (png_get_bit_depth(decoder, info) == 16) {
        png_set_strip_16(decoder);
    }
    if (color == PNG_COLOR_TYPE_GRAY || color == PNG_COLOR_TYPE_GRAY_ALPHA) {
        png_set_gray_to_rgb(decoder);
    }
    if (!transparent) {
        png_set_add_alpha(decoder, 0xff, PNG_FILLER_AFTER);
    }
    png_set_interlace_handling(decoder);
    png_read_update_info(decoder, info);
    if (png_get_rowbytes(decoder, info) != 4 * static_cast<std::size_t>(width) ||
        png_get_image_width(decoder, info) != static_cast<png_uint_32>(width) ||
        png_get_image_height(decoder, info) != static_cast<png_uint_32>(height)) {
        return false;
    }
    png_read_image(decoder, rows);
    png_read_end(decoder, nullptr);
    return true;
}

}  // namespace

void Https::Close::operator()(void *handle) const noexcept
{
    curl_easy_cleanup(static_cast<CURL *>(handle));
}

Https::Https(std::stop_token stop, std::chrono::seconds budget)
    : stop_(stop), deadline_(Clock::now() + budget)
{
    static const CurlGlobal curl;
    if (curl.status == CURLE_OK && active()) {
        session_.reset(curl_easy_init());
    }
}

HttpReply Https::get(std::string_view host, std::string_view path, std::size_t limit, int receive_ms) const
{
    const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline_ - Clock::now());
    const auto timeout = static_cast<long>(remaining.count());
    if (!session_ || stop_.stop_requested() || timeout <= 0) {
        return {};
    }
    auto *handle = static_cast<CURL *>(session_.get());
    curl_easy_reset(handle);  // Keep the handle's connection and DNS caches across lookups.
    const auto url = std::string("https://").append(host).append(path);
    const auto stall_seconds = std::max(1L, (static_cast<long>(receive_ms) + 999) / 1000);
    Transfer transfer{stop_, limit};
    if (curl_easy_setopt(handle, CURLOPT_URL, url.c_str()) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_PROTOCOLS_STR, "https") != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_SSL_VERIFYPEER, 1L) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_SSL_VERIFYHOST, 2L) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_USERAGENT, "EnderSkull") != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 0L) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_NETRC, static_cast<long>(CURL_NETRC_IGNORED)) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_FAILONERROR, 1L) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT_MS, std::min(2000L, timeout)) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_TIMEOUT_MS, timeout) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_LOW_SPEED_LIMIT, 1L) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_LOW_SPEED_TIME, stall_seconds) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_NOPROGRESS, 0L) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_XFERINFOFUNCTION, progress) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_XFERINFODATA, &transfer) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_HEADERFUNCTION, countHeader) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_HEADERDATA, &transfer) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, writeBody) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_WRITEDATA, &transfer) != CURLE_OK) {
        return {};
    }
    const auto result = curl_easy_perform(handle);
    long status = 0;
    if (!active() || (result != CURLE_OK && result != CURLE_HTTP_RETURNED_ERROR) ||
        curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &status) != CURLE_OK) {
        return {};
    }
    return {static_cast<unsigned long>(status), status == 200 ? std::move(transfer.body) : std::string{}};
}

std::optional<std::string> detail::decodePngPixels(std::string_view png, int width, int height)
{
    const auto stride = 4 * static_cast<std::size_t>(width);
    std::string rgba(stride * static_cast<std::size_t>(height), '\0');
    std::vector<png_bytep> rows(static_cast<std::size_t>(height));
    for (std::size_t y = 0; y < rows.size(); ++y) {
        rows[y] = reinterpret_cast<png_bytep>(rgba.data() + y * stride);
    }
    auto *decoder = png_create_read_struct(
        PNG_LIBPNG_VER_STRING, nullptr, [](png_structp p, png_const_charp) { png_longjmp(p, 1); },
        [](png_structp, png_const_charp) {});
    if (!decoder) {
        return std::nullopt;
    }
    auto *info = png_create_info_struct(decoder);
    const bool decoded = info && readPixels(decoder, info, png, rows.data(), width, height);
    png_destroy_read_struct(&decoder, &info, nullptr);
    if (!decoded) {
        return std::nullopt;
    }
    return rgba;
}

}  // namespace enderskull
