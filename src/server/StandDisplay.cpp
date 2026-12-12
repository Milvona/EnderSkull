#include "server/StandDisplay.h"

#include "display/SceneSafety.h"
#include "server/DisplayPlayers.h"
#include "server/ServerAccess.h"

#include <algorithm>
#include <limits>

namespace enderskull {
namespace {

using namespace standprobe;

constexpr std::size_t kMaxViewers = 256;

bool standPacket(int id)
{
    switch (id) {
    case AddActor:
    case RemoveActor:
    case MoveActorAbsolute:
    case MobArmorEquipment:
    case SetActorData:
    case ChangeDimension:
    case MoveActorDelta:
        return true;
    default:
        return false;
    }
}

}  // namespace

StandView::Send StandDisplay::sender(const endstone::Player *player)
{
    if (!player) {
        return {};  // Initial equipment may arrive before PlayerJoin.
    }
    return [this, player](const protocol::Packet &packet) {
        const SendScope scope(mSending);
        send(*player, packet);
    };
}

void StandDisplay::observe(endstone::PacketSendEvent &event)
{
    const auto id = event.getPacketId();
    if (mSending || event.getSubClientId() != 0 || !standPacket(id)) {
        return;
    }
    const auto address = event.getAddress();
    if (address.getHostname().empty() || address.getPort() == 0) {
        return;
    }
    auto it = mViewers.find(address);
    if (it == mViewers.end()) {
        if ((id != AddActor && id != MobArmorEquipment && id != SetActorData) ||
            mViewers.size() >= kMaxViewers) {
            return;
        }
        it = mViewers.try_emplace(address).first;
    }
    auto &view = it->second;
    // A new event may advance a deadline. Postponed or cancelled work only causes an early wake.
    struct Schedule {
        std::uint64_t &wake;
        const StandView &view;
        ~Schedule()
        {
            wake = std::min(wake, view.nextWake());
        }
    } schedule{mNextWake, view};
    if (auto replacement = view.observe(mTick, id, event.getPayload(), sender(event.getPlayer()))) {
        event.setPayload(*replacement);
    }
}

void StandDisplay::refresh(DisplayPlayers &players, AnimatedSkins &skins, ActorId &nextActor)
{
    if (++mTick < mNextWake) {
        return;
    }
    bool active = false;
    for (auto it = mViewers.begin(); it != mViewers.end();) {
        auto &view = it->second;
        if (view.expired(mTick)) {
            it = mViewers.erase(it);
            continue;
        }
        view.expireEarly(mTick);
        active |= view.due(mTick);
        ++it;
    }
    Cleanup refresh;
    if (active) {
        for (const auto *player : players.online()) {
            if (const auto it = mViewers.find(player->getAddress());
                it != mViewers.end() && it->second.due(mTick) &&
                protocol::supports(player->getGameVersion())) {
                refresh.attempt([&] { it->second.refresh(mTick, skins, nextActor, sender(player)); });
            }
        }
    }
    mNextWake = std::numeric_limits<std::uint64_t>::max();
    for (const auto &[_, view] : mViewers) {
        mNextWake = std::min(mNextWake, view.nextWake());
    }
    refresh.rethrow();
}

void StandDisplay::forget(const endstone::Player &player)
{
    mViewers.erase(player.getAddress());  // The client already discarded the view.
}

void StandDisplay::join(const endstone::Player &player)
{
    const auto address = player.getAddress();
    if (!protocol::supports(player.getGameVersion()) || address.getHostname().empty() ||
        address.getPort() == 0) {
        return;
    }
    auto it = mViewers.find(address);
    if (it == mViewers.end() && mViewers.size() < kMaxViewers) {
        it = mViewers.try_emplace(address).first;
    }
    if (it != mViewers.end()) {
        it->second.join(mTick);
        mNextWake = std::min(mNextWake, it->second.nextWake());
    }
}

void StandDisplay::clear(endstone::Server &server)
{
    Cleanup cleanup;
    for (const auto *player : server.getOnlinePlayers()) {
        if (const auto it = mViewers.find(player->getAddress()); it != mViewers.end()) {
            cleanup.attempt([&] { it->second.clear(sender(player)); });
        }
    }
    mViewers.clear();
    mNextWake = std::numeric_limits<std::uint64_t>::max();
    cleanup.rethrow();
}

}  // namespace enderskull
