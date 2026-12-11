#pragma once

#include "display/Wear.h"
#include "protocol/FrameWire.h"
#include "protocol/Packets.h"

#include <endstone/endstone.hpp>
#include <unordered_map>

namespace enderskull {

class AnimatedSkins;
class SceneBlocks;

// Mirrors only frame data delivered to this client. The actual item and block actor are untouched.
class FrameDisplay {
  public:
    void observe(endstone::PacketSendEvent &event, SceneBlocks &blocks);
    void refresh(endstone::Server &server, SceneBlocks &blocks, AnimatedSkins &skins, ActorId &nextActor);
    void unload(std::string_view dimension, ChunkPos chunk);
    void join(const endstone::Player &player);
    void forget(const endstone::Player &player);
    void clear(endstone::Server &server);

  private:
    struct Visual {
        WearActor actor;
        std::uint64_t born;
        int face;
        int turn;
        std::optional<protocol::Packet> add;
        bool revealed = false;
        bool shown = false;
    };

    struct Entry {
        std::string key;
        std::string original;
        std::string masked;
        std::optional<Visual> visual;
        std::uint8_t turn;
        bool glow;
        bool unavailable = false;
        bool unloaded = false;
        bool remask = false;
    };

    struct Audience {
        std::string dimension;
        std::map<BlockPos, Entry> frames;
        std::uint64_t ready_at = 0;
        std::uint64_t created = 0;
    };

    void send(const endstone::Player &player, const protocol::Packet &packet);
    void record(const endstone::Player &player, const endstone::SocketAddress &address,
                const protocol::FrameUpdate &update, std::string_view original,
                endstone::PacketSendEvent *event, SceneBlocks &blocks);
    void retire(const endstone::Player &player, Entry &entry, bool restore);
    void refreshAudience(const endstone::Player &player, Audience &audience, SceneBlocks &blocks,
                         AnimatedSkins &skins, ActorId &nextActor);

    std::unordered_map<endstone::SocketAddress, Audience> mViewers;
    std::uint64_t mTick = 0;
    bool mSending = false;
};

}  // namespace enderskull
