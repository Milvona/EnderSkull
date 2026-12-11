#pragma once

#include "protocol/Packets.h"

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

namespace enderskull {

inline constexpr std::string_view kUntrustedAvatarTail{"\0\0\x05"
                                                       "false\0",
                                                       9};
inline constexpr std::size_t kMaxStoredPersona = 4 * 1024 * 1024 + 256;

struct SkinImageView {
    std::string_view rgba;
    std::uint32_t width;
    std::uint32_t height;
};

struct AppearanceView {
    ActorUuid source;
    std::string_view skin_id;
    std::string_view before_full_id;
    std::string_view full_id;
    std::string_view after_full_id;
    bool persona;
    SkinImageView image{};
    bool synthetic = false;
};

struct AvatarAppearance {
    std::string skin_id;
    std::string before_full_id;
    std::string full_id;
    std::string after_full_id;
    bool persona;
};

// Returned views borrow the packet. No identity or trust data is retained in a preview.
[[nodiscard]] std::optional<std::vector<AppearanceView>> readAppearances(protocol::PacketId id,
                                                                         std::string_view payload);
[[nodiscard]] AvatarAppearance previewAppearance(const AppearanceView &source);
[[nodiscard]] bool isPersonaKey(std::string_view key) noexcept;
[[nodiscard]] std::string avatarSkinId(std::string_view before, std::string_view after, bool persona);
[[nodiscard]] bool validStoredPersona(std::string_view key, std::string_view wire);
[[nodiscard]] std::optional<std::string> prepareAnimatedPersona(std::string_view key, std::string_view wire);

// Endstone's public Skin API has pixels but no arm size. Match the wire hint only to those exact pixels.
class ClassicArmHints {
  public:
    void observe(std::span<const AppearanceView> entries);
    [[nodiscard]] std::optional<bool> slim(const ActorUuid &source, std::string_view rgba, int width,
                                           int height) const;
    void erase(const ActorUuid &source);
    void clear();

  private:
    struct Hint {
        std::string digest;
        bool slim;
    };

    mutable std::mutex mutex_;
    std::map<ActorUuid, Hint> hints_;
};

class AvatarCapture {
  public:
    [[nodiscard]] bool arm(const ActorUuid &viewer, const ActorUuid &source);
    void observe(std::span<const AppearanceView> entries);
    [[nodiscard]] std::shared_ptr<const AvatarAppearance> take(const ActorUuid &viewer);
    void cancel(const ActorUuid &viewer);
    void clear();

  private:
    struct Request {
        ActorUuid source;
        std::shared_ptr<const AvatarAppearance> result;
    };

    void updateWaiting();

    std::atomic_bool waiting_{false};
    std::mutex mutex_;
    std::map<ActorUuid, Request> requests_;
};

// Decode once; both observers consume packet-borrowed views synchronously.
void observeAppearancePacket(protocol::PacketId id, std::string_view payload, ClassicArmHints &hints,
                             AvatarCapture &capture);

}  // namespace enderskull
