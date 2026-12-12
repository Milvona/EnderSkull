#pragma once

#include "display/Wear.h"
#include "protocol/Packets.h"
#include "protocol/StandTrace.h"

#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace enderskull {

class AnimatedSkins;
class Cleanup;

// One primary recipient's outbound stream. No SDK objects or packet views outlive an observation.
class StandView {
  public:
    using Send = std::function<void(const protocol::Packet &)>;

    void join(std::uint64_t tick) noexcept;
    [[nodiscard]] bool expired(std::uint64_t tick) const noexcept;
    [[nodiscard]] std::uint64_t nextWake() const noexcept;
    void expireEarly(std::uint64_t tick)
    {
        mTrace.advanceTo(tick);
    }
    [[nodiscard]] bool due(std::uint64_t tick) const noexcept;
    [[nodiscard]] std::optional<std::string> observe(std::uint64_t tick, int id, std::string_view payload,
                                                     const Send &send);
    void refresh(std::uint64_t tick, AnimatedSkins &skins, ActorId &nextActor, const Send &send);
    void clear(const Send &send);

  private:
    static constexpr auto kNever = std::numeric_limits<std::uint64_t>::max();

    struct Visual {
        WearActor actor;
        std::uint64_t born;
        float yaw;
        ActorId carrier;
        std::optional<protocol::Packet> add;
        std::int32_t marker = 0;
        std::uint64_t hurtSequence = 0, hurtExpiry = kNever;
        bool revealed = false, attached = false, shown = false;
    };

    struct Entry {
        standprobe::EquipmentOverlay slot;
        std::optional<Visual> visual{};
        std::uint64_t retryAt = 0;
        [[nodiscard]] std::uint64_t deadline() const noexcept;
    };

    static void retire(Entry &entry, bool restore, const Send &send, Cleanup &cleanup);
    static void sync(std::uint64_t tick, Visual &visual, const standprobe::StandSample &sample,
                     const Send &send);
    void schedule() noexcept;

    standprobe::Trace mTrace{true};
    std::map<std::uint64_t, Entry> mEntries;
    std::uint64_t mLastPacket = 0, mReadyAt = 0, mNext = kNever;
};

}  // namespace enderskull
