#pragma once

#include "protocol/Packets.h"

#include <array>
#include <exception>
#include <functional>
#include <utility>

namespace enderskull {

class SendScope {
  public:
    explicit SendScope(bool &sending) noexcept : mSending(sending), mPrevious(std::exchange(sending, true))
    {
    }
    SendScope(const SendScope &) = delete;
    SendScope &operator=(const SendScope &) = delete;
    ~SendScope()
    {
        mSending = mPrevious;
    }

  private:
    bool &mSending;
    bool mPrevious;
};

// Every rollback action runs even if a prior send failed. Report the first failure at the boundary.
class Cleanup {
  public:
    template <typename Action> bool attempt(Action &&action) noexcept
    {
        try {
            std::forward<Action>(action)();
            return true;
        }
        catch (...) {
            if (!mFailure) {
                mFailure = std::current_exception();
            }
            return false;
        }
    }

    void rethrow() const
    {
        if (mFailure) {
            std::rethrow_exception(mFailure);
        }
    }

  private:
    std::exception_ptr mFailure;
};

// The list entry and the entity have separate lifetimes, including during a failed AddPlayer.
template <typename Send>
void sendDespawn(const ActorUuid &uuid, ActorId actor, const Send &send, bool added = true)
{
    Cleanup cleanup;
    for (const auto &packet : protocol::despawnAvatar(uuid, actor)) {
        if (added || packet.id != protocol::PacketId::RemoveActor) {
            cleanup.attempt([&] { send(packet); });
        }
    }
    cleanup.rethrow();
}

// Immediate spawns are published only after the complete sequence, including legacy unlisting.
template <typename Packets, typename Send>
void sendSpawn(const ActorUuid &uuid, ActorId actor, const Packets &packets, const Send &send)
{
    bool added = false;
    try {
        for (const protocol::Packet &packet : packets) {
            added |= packet.id == protocol::PacketId::AddPlayer;
            send(packet);
        }
    }
    catch (...) {
        Cleanup rollback;
        rollback.attempt([&] { sendDespawn(uuid, actor, send, added); });
        throw;
    }
}

template <typename Send>
void sendSpawn(const ActorUuid &uuid, ActorId actor, const protocol::PreparedSpawn &spawn, const Send &send)
{
    sendSpawn(uuid, actor, std::array{std::cref(*spawn.list), std::cref(spawn.add)}, send);
}

}  // namespace enderskull
