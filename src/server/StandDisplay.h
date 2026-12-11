#pragma once

#include "display/Wear.h"
#include "protocol/Packets.h"
#include "protocol/StandTrace.h"

#include <endstone/endstone.hpp>
#include <unordered_map>

namespace enderskull {

class AnimatedSkins;

// Visual state belongs to a recipient and a visible stand, never to the inventory or world save.
// Endstone invokes PacketSendEvent synchronously on the server thread.
class StandDisplay {
  public:
    void observe(endstone::PacketSendEvent &event);
    void refresh(endstone::Server &server, AnimatedSkins &skins, ActorId &nextActor);
    void join(const endstone::Player &player);
    void forget(const endstone::Player &player);
    void clear(endstone::Server &server);

  private:
    struct Visual {
        WearActor actor;
        std::uint64_t born;
        float yaw;
        ActorId carrier;
        std::int32_t marker = 0;
        std::uint64_t hurt_sequence = 0, hurt_seen = 0;
        std::optional<protocol::Packet> spawn_packet{};
        bool revealed = false, attached = false, shown = false;
    };

    struct Entry {
        standprobe::EquipmentOverlay slot;
        std::optional<Visual> visual{};
        bool missing_skin = false;
    };

    struct Audience {
        standprobe::Trace trace{true};
        std::map<std::uint64_t, Entry> entries;
        std::uint64_t last_packet = 0, ready_at = 0;
    };

    void send(const endstone::Player &player, const protocol::Packet &packet);
    void equipment(const endstone::Player &player, std::string_view payload);
    void retire(const endstone::Player *player, Entry &entry, bool restore);
    void sync(const endstone::Player &player, Visual &visual, const standprobe::StandSample &sample);
    void refreshAudience(const endstone::Player &player, Audience &audience, AnimatedSkins &skins,
                         ActorId &nextActor);

    std::unordered_map<endstone::SocketAddress, Audience> mViewers;
    std::uint64_t mTick = 0;
    bool mSending = false;
};

}  // namespace enderskull
