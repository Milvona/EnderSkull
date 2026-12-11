#pragma once

#include "display/Wear.h"
#include "protocol/Packets.h"

#include <endstone/util/socket_address.h>
#include <unordered_map>
#include <unordered_set>

namespace endstone {
class Player;
}

namespace enderskull {

// Endstone 0.11.15 dispatches PacketSendEvent and player lifecycle events on the server thread.
class WearAudience {
  public:
    void addPlayer(const endstone::Player &player);
    void forgetPlayer(const endstone::Player &player);
    void observe(protocol::PacketId id, const endstone::SocketAddress &address, std::string_view payload);

    [[nodiscard]] bool sees(const endstone::SocketAddress &address, std::uint64_t runtime) const;
    [[nodiscard]] EquipmentChanges::Ids takeEquipmentChanges()
    {
        return mEquipment.take();
    }
    void clear();

  private:
    void forgetRuntime(std::uint64_t runtime);

    EquipmentChanges mEquipment;
    std::unordered_map<ActorId, std::uint64_t> mIds;
    std::unordered_map<endstone::SocketAddress, std::unordered_set<std::uint64_t>> mViewers;
};

}  // namespace enderskull
