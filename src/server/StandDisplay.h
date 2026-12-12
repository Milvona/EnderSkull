#pragma once

#include "display/StandView.h"

#include <endstone/endstone.hpp>
#include <limits>
#include <unordered_map>

namespace enderskull {

class DisplayPlayers;

class StandDisplay {
  public:
    void observe(endstone::PacketSendEvent &event);
    void refresh(DisplayPlayers &players, AnimatedSkins &skins, ActorId &nextActor);
    void join(const endstone::Player &player);
    void forget(const endstone::Player &player);
    void clear(endstone::Server &server);

  private:
    [[nodiscard]] StandView::Send sender(const endstone::Player *player);

    std::unordered_map<endstone::SocketAddress, StandView> mViewers;
    std::uint64_t mTick = 0;
    std::uint64_t mNextWake = std::numeric_limits<std::uint64_t>::max();
    bool mSending = false;
};

}  // namespace enderskull
