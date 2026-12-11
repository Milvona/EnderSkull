#include "commands/Messages.h"
#include "display/AnimatedSkins.h"
#include "display/Wear.h"
#include "platform/Crypto.h"
#include "server/Plugin.h"
#include "server/SceneBlocks.h"
#include "server/SceneSafety.h"
#include "server/ServerAccess.h"

#include <utility>

namespace enderskull {

namespace {

constexpr int kRadius = 24;
constexpr std::uint64_t kWearReconcileTicks = 20;
constexpr std::size_t kWearViewLimit = 8;

}  // namespace

void EnderSkullPlugin::readHelmet(const endstone::Player &player, HelmetWear &state, AnimatedSkins &skins)
{
    state.update(skullSkinKey(player.getInventory().getHelmet()), mWearRevision,
                 [&](std::string_view id) { return skins.get(id); });
}

void EnderSkullPlugin::removeWear(const endstone::Player &player, const WearActor &actor)
{
    Cleanup cleanup;
    for (const auto &packet : protocol::despawnAvatar(actor.uuid, actor.id)) {
        cleanup.attempt([&] { send(player, packet); });
    }
    cleanup.rethrow();
}

void EnderSkullPlugin::clearWear(const endstone::Player &player, Viewer &state)
{
    Cleanup cleanup;
    state.wear.clear([&](const WearActor &actor) { cleanup.attempt([&] { removeWear(player, actor); }); });
    cleanup.rethrow();
}

void EnderSkullPlugin::refreshWear(AnimatedSkins &skins)
{
    ++mWearTick;
    const bool reconcile = mWearTick % kWearReconcileTicks == 0;
    const auto dirty = mWearAudience.takeEquipmentChanges();
    if (!reconcile && dirty.empty() && !mHadWorn) {
        return;
    }
    const bool previously_worn = std::exchange(mHadWorn, false);
    try {
        const auto players = getServer().getOnlinePlayers();
        struct Target {
            std::uint64_t id;
            endstone::SocketAddress address;
            std::string dimension;
            Point feet;
            AnimatedSkins::Visual skin;
            WearTarget wear;
        };
        std::vector<Target> active;
        for (const auto *owner : players) {
            const auto it = mViewers.find(owner->getUniqueId());
            if (it == mViewers.end() || !owner->isValid() || owner->isDead()) {
                continue;
            }
            const auto runtime = owner->getRuntimeId();
            auto &helmet = it->second.helmet;
            if (reconcile || dirty.contains(runtime)) {
                readHelmet(*owner, helmet, skins);
            }
            if (!helmet.visual()) {
                continue;
            }
            mHadWorn = true;
            if (it->second.ready_frame > mFrame || owner->isSneaking() || owner->isGliding() ||
                owner->isFlying() || owner->isInWater() || owner->isInLava() ||
                owner->getGameMode() == endstone::GameMode::Spectator) {
                continue;
            }
            const auto address = owner->getAddress();
            const auto location = owner->getLocation();
            const Point feet{location.getX(), location.getY(), location.getZ()};
            const auto pose = wearPose(feet, location.getPitch(), location.getYaw());
            if (pose && !address.getHostname().empty() && address.getPort() != 0) {
                active.push_back({runtime,
                                  address,
                                  dimensionKey(owner->getDimension()),
                                  feet,
                                  helmet.visual(),  // Keep the wire alive across nested packet callbacks.
                                  {helmet.revision(), *pose, *helmet.visual()}});
            }
        }
        if (!previously_worn && !mHadWorn) {
            return;
        }
        for (const auto *viewer : players) {
            const auto it = mViewers.find(viewer->getUniqueId());
            if (it == mViewers.end() || it->second.ready_frame > mFrame ||
                !protocol::supports(viewer->getGameVersion())) {
                continue;
            }
            const auto here = viewer->getLocation();
            const Point position{here.getX(), here.getY(), here.getZ()};
            const auto dimension = dimensionKey(viewer->getDimension());
            const auto address = viewer->getAddress();
            const auto viewer_id = viewer->getRuntimeId();
            WearTargets targets;
            for (const auto &target : active) {
                // No wearer or same-connection split-screen recipient ever gets this fake actor.
                if (!otherWearClient(viewer_id, target.id, target.address == address) ||
                    target.dimension != dimension ||
                    distanceSquared(position, target.feet) > kRadius * kRadius ||
                    !mWearAudience.sees(address, target.id)) {
                    continue;
                }
                targets.emplace(target.id, target.wear);
                if (targets.size() == kWearViewLimit) {
                    break;
                }
            }
            it->second.wear.refresh(
                viewer_id, targets, mNextActor, mWearTick,
                [&](ActorId id, const WearTarget &target) {
                    const WearActor actor{randomActorUuid(), id};
                    for (const auto &packet :
                         protocol::spawnWornPersona(actor.uuid, id, target.pose, target.skin)) {
                        send(*viewer, packet);
                    }
                    return actor;
                },
                [&](ActorId id, const WearPose &pose) { send(*viewer, protocol::moveWornPersona(id, pose)); },
                [&](ActorId id) { send(*viewer, protocol::reveal(id)); },
                [&](ActorId id) {
                    for (const auto &packet : protocol::animatePersonaHead(id)) {
                        send(*viewer, packet);
                    }
                },
                [&](const WearActor &actor) { removeWear(*viewer, actor); });
        }
    }
    catch (const std::exception &error) {
        mHadWorn = true;
        getLogger().error(msg::kRefreshWearFailed.get(serverLanguage(getServer()), error.what()));
    }
}

}  // namespace enderskull
