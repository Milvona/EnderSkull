#include "appearance/BedrockModel.h"
#include "commands/Messages.h"
#include "display/AnimatedSkins.h"
#include "display/SceneSafety.h"
#include "platform/Crypto.h"
#include "protocol/Packets.h"
#include "server/Plugin.h"
#include "server/SceneBlocks.h"
#include "server/ServerAccess.h"
#include "world/Head.h"

#include <map>
#include <utility>

namespace enderskull {

namespace {

constexpr int kRadius = 24;
constexpr std::size_t kMaxVisible = 16;

template <typename Block> BlockPos blockPosition(const Block &block)
{
    return {block.getX(), block.getY(), block.getZ()};
}

void removeHeadActor(const endstone::Player &viewer, const HeadActor &actor)
{
    if (!actor.list_entry) {
        send(viewer, protocol::remove(actor.id));
        return;
    }
    sendDespawn(*actor.list_entry, actor.id, [&](const auto &packet) { send(viewer, packet); });
}

}  // namespace

struct EnderSkullPlugin::PlacedSkins {
    explicit PlacedSkins(const Store &store) : animated(store)
    {
    }

    AnimatedSkins animated;
    std::map<std::string, AnimatedSkins::Visual, std::less<>> stored;
    std::map<std::string, std::optional<HeadModel>, std::less<>> models;
};

void EnderSkullPlugin::clearView(const endstone::Player &viewer, Viewer &state)
{
    Cleanup cleanup;
    state.view.clear(
        [&](const HeadActor &actor) { cleanup.attempt([&] { removeHeadActor(viewer, actor); }); });
    cleanup.rethrow();
}

void EnderSkullPlugin::onPlace(endstone::BlockPlaceEvent &event)
{
    // Endstone exposes the proposed placement before Bedrock mutates the block.
    const auto &block = event.getBlockPlacedState();
    if (block.getType() != kHeadBlock) {
        mSceneBlocks.invalidateAll();
        return;
    }
    const auto pos = blockPosition(block);
    auto dimension = dimensionKey(block.getDimension());
    mSceneBlocks.invalidate(dimension, pos);
    std::optional<Head> placement;
    if (auto skin = skullSkinKey(event.getPlayer().getInventory().getItemInMainHand());
        skin && mStore->hasSkin(*skin)) {
        const auto &against = event.getBlockAgainst();
        const auto yaw = event.getPlayer().getLocation().getYaw();
        placement = Head{std::move(*skin), headFacing(yaw, pos.x - against.getX(), pos.z - against.getZ())};
    }
    mPending.set(std::move(dimension), pos, true, std::move(placement));
}

void EnderSkullPlugin::onBreak(endstone::BlockBreakEvent &event)
{
    const auto &block = event.getBlock();
    if (block.getType() != kHeadBlock) {
        mSceneBlocks.invalidateAll();
        return;
    }
    auto dimension = dimensionKey(block.getDimension());
    const auto pos = blockPosition(block);
    mSceneBlocks.invalidate(dimension, pos);
    mPending.set(std::move(dimension), pos, false);
}

void EnderSkullPlugin::commitPending()
{
    const auto *level = getServer().getLevel();
    if (mPending.empty() || !level) {
        return;
    }
    std::map<std::string, const endstone::Dimension *, std::less<>> dimensions;
    for (auto *dimension : level->getDimensions()) {
        dimensions.emplace(dimensionKey(*dimension), dimension);
    }
    mPending.flush(
        [&](std::string_view dimension, BlockPos pos) {
            const auto found = dimensions.find(dimension);
            return found == dimensions.end() ? BlockKind::Unloaded
                                             : mSceneBlocks.read(*found->second, dimension, pos).kind;
        },
        [&](std::span<const HeadWrite> changes) { mStore->writeHeads(changes); },
        [&](std::string_view dimension, ChunkPos chunk) { mChunks.invalidate(dimension, chunk); });
}

void EnderSkullPlugin::refresh()
{
    ++mFrame;
    Cleanup scenes;
    scenes.attempt([&] {
        if (!mAvatarRejoins.empty()) {
            const auto now = Clock::now();
            std::erase_if(mAvatarRejoins, [&](const auto &entry) {
                if (entry.second.expires > now) {
                    return false;
                }
                mAvatarCapture.cancel(entry.first);
                return true;
            });
        }
        const auto players = getServer().getOnlinePlayers();
        deliverLookups(players);
        commitPending();
        const auto round = mSceneBlocks.beginRound(players.size() > 1);
        PlacedSkins skins(*mStore);
        for (auto *player : players) {
            const auto it = mViewers.find(player->getUniqueId());
            if (it == mViewers.end() || it->second.ready_frame > mFrame) {
                continue;
            }
            const auto version = player->getGameVersion();
            if (protocol::supports(version)) {
                scenes.attempt([&] { refreshAvatar(*player, it->second); });
                scenes.attempt([&] { refreshViewer(*player, it->second, version, skins); });
            }
        }
    });
    reportRefresh(scenes);
}

void EnderSkullPlugin::refreshViewer(const endstone::Player &player, Viewer &state, std::string_view version,
                                     PlacedSkins &skins)
{
    auto &dimension = player.getDimension();
    auto dimension_id = dimensionKey(dimension);
    if (state.dimension != dimension_id) {
        clearView(player, state);
        state.dimension = std::move(dimension_id);
    }
    const auto location = player.getLocation();
    const Point center{location.getX() - 0.5F, location.getY(), location.getZ() - 0.5F};
    const auto nearby = mChunks.nearby(
        state.dimension, center, kRadius, kMaxVisible,
        [&](ChunkPos chunk) { return mStore->loadChunk(state.dimension, chunk); },
        [&](BlockPos pos, const Head &) {
            return mSceneBlocks.read(dimension, state.dimension, pos).kind == BlockKind::Head;
        });

    const auto transmit = [&](const auto &packet) { send(player, packet); };
    bool large_spawned = false;  // Stagger visual snapshots when a viewer enters range.
    state.view.refresh(
        nearby, mNextActor, mFrame,
        [&](ActorId actor, BlockPos pos, const Head &head) -> std::optional<HeadActor> {
            const bool persona = isPersonaKey(head.skin_key);
            const bool model = isModelKey(head.skin_key);
            if (large_spawned && (persona || model || isClassicSkinKey(head.skin_key))) {
                return std::nullopt;
            }
            if (model) {
                const auto [entry, inserted] = skins.models.try_emplace(head.skin_key);
                if (inserted) {
                    entry->second = mStore->loadModel(head.skin_key);
                }
                if (!entry->second) {
                    return std::nullopt;
                }
                const auto uuid = randomActorUuid();
                sendSpawn(uuid, actor,
                          protocol::spawnModel(uuid, actor, modelPosition(pos, head.facing), head.facing.yaw,
                                               head.skin_key, *entry->second, version),
                          transmit);
                large_spawned = true;
                return HeadActor{actor, mFrame + 2, uuid};
            }
            const bool animated = !persona || !state.head_mask;
            const auto stored = skins.stored.find(head.skin_key);
            const auto animatedSkin =
                animated ? skins.animated.get(head.skin_key,
                                              persona && stored != skins.stored.end() && stored->second
                                                  ? std::string_view(*stored->second)
                                                  : std::string_view{})
                         : AnimatedSkins::Visual{};
            const auto storedSkin = [&]() -> const AnimatedSkins::Visual & {
                const auto [entry, inserted] = skins.stored.try_emplace(head.skin_key);
                if (inserted) {
                    auto wire =
                        persona ? mStore->loadPersona(head.skin_key) : mStore->loadSkin(head.skin_key);
                    if (wire) {
                        entry->second = std::make_shared<const std::string>(std::move(*wire));
                    }
                }
                return entry->second;
            };
            if (persona || animatedSkin) {
                const auto &visual = animated ? animatedSkin : storedSkin();
                if (!visual) {
                    return std::nullopt;
                }
                const auto mode =
                    animated ? protocol::PersonaPlacement::Animated : protocol::PersonaPlacement::Masked;
                const auto uuid = randomActorUuid();
                sendSpawn(uuid, actor,
                          skins.animated.spawns.placed(uuid, actor, pos, head.facing, visual, mode),
                          transmit);
                large_spawned = true;
                const auto reveal = mFrame + kAnimatedHeadRevealFrames;
                return HeadActor{actor, reveal, uuid, animated ? reveal + 2 : 0};
            }
            const auto &legacy = storedSkin();
            if (!legacy || textureWidth(legacy->size()) == 0) {
                return std::nullopt;
            }
            const auto uuid = randomActorUuid();
            sendSpawn(uuid, actor,
                      protocol::spawn(uuid, actor, modelPosition(pos, head.facing), head.facing.yaw,
                                      head.skin_key, *legacy, version),
                      transmit);
            return HeadActor{actor, mFrame + 1, {}};
        },
        [&](ActorId actor) { send(player, protocol::reveal(actor)); },
        [&](const HeadActor &actor) { removeHeadActor(player, actor); },
        [&](ActorId actor) {
            for (const auto &packet : protocol::animatePersonaHead(actor)) {
                send(player, packet);
            }
        });
}

}  // namespace enderskull
