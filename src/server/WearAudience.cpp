#include "server/WearAudience.h"

#include <endstone/player.h>

namespace enderskull {

void WearAudience::addPlayer(const endstone::Player &player)
{
    const auto unique = player.getId();
    const auto runtime = player.getRuntimeId();
    if (const auto it = mIds.find(unique); it != mIds.end() && it->second != runtime) {
        forgetRuntime(it->second);
    }
    mIds.insert_or_assign(unique, runtime);
    mEquipment.watch(runtime);  // Join, respawn or dimension change: re-read the committed slot.
}

void WearAudience::forgetPlayer(const endstone::Player &player)
{
    if (const auto it = mIds.find(player.getId()); it != mIds.end()) {
        forgetRuntime(it->second);
        mIds.erase(it);
    }
    mViewers.erase(player.getAddress());
}

void WearAudience::observe(protocol::PacketId id, const endstone::SocketAddress &address,
                           std::string_view payload)
{
    constexpr std::size_t kLimit = 256;
    if (address.getHostname().empty() || !address.getPort()) {
        return;
    }
    if (id == protocol::PacketId::MobArmorEquipment) {
        if (const auto owner = protocol::armorOwnerRuntimeId(payload)) {
            mEquipment.mark(*owner);  // The payload names the wearer, not the packet recipient.
        }
    }
    else if (id == protocol::PacketId::AddPlayer) {
        const auto runtime = protocol::addedPlayerRuntimeId(payload);
        if (!runtime || !*runtime || *runtime >= static_cast<std::uint64_t>(protocol::kFirstSyntheticActor)) {
            return;
        }
        auto it = mViewers.find(address);
        if (it == mViewers.end() && mViewers.size() < kLimit) {
            it = mViewers.try_emplace(address).first;
        }
        if (it != mViewers.end() && it->second.size() < kLimit) {
            it->second.insert(*runtime);
        }
    }
    else if (id == protocol::PacketId::RemoveActor) {
        const auto unique = protocol::removedActorId(payload);
        if (!unique || *unique >= protocol::kFirstSyntheticActor) {
            return;
        }
        const auto net = mIds.find(*unique);
        const auto it = mViewers.find(address);
        if (net != mIds.end() && it != mViewers.end()) {
            it->second.erase(net->second);
        }
    }
    else if (id == protocol::PacketId::ChangeDimension) {
        mViewers.erase(address);
    }
}

bool WearAudience::sees(const endstone::SocketAddress &address, std::uint64_t runtime) const
{
    const auto it = mViewers.find(address);
    return it != mViewers.end() && it->second.contains(runtime);
}

void WearAudience::clear()
{
    mViewers.clear();
    mIds.clear();
    mEquipment = {};
}

void WearAudience::forgetRuntime(std::uint64_t runtime)
{
    mEquipment.forget(runtime);
    for (auto &[_, known] : mViewers) {
        known.erase(runtime);
    }
}

}  // namespace enderskull
