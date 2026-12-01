#pragma once

#include "frame_wire.h"
#include "packets.h"
#include "wear.h"

#include <endstone/endstone.hpp>
#include <unordered_map>

namespace enderskull {

class ChunkCache;
class Store;

// Mirrors only frame data delivered to this client. The actual item and block actor are untouched.
class FrameDisplay {
  public:
    void observe(endstone::PacketSendEvent &event);
    void refresh(endstone::Server &server, const Store &store, const ChunkCache &chunks, ActorId &next_actor);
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
                endstone::PacketSendEvent *event);
    void retire(const endstone::Player &player, Entry &entry, bool restore);
    void refreshAudience(const endstone::Player &player, Audience &audience, const Store &store,
                         const ChunkCache &chunks, ActorId &next_actor);

    std::unordered_map<endstone::SocketAddress, Audience> viewers_;
    std::uint64_t tick_ = 0;
    bool sending_ = false;
};

}  // namespace enderskull
