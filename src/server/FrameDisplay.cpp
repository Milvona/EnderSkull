#include "server/FrameDisplay.h"

#include "appearance/Appearance.h"
#include "display/AnimatedSkins.h"
#include "display/FramePose.h"
#include "display/SceneSafety.h"
#include "platform/Crypto.h"
#include "server/DisplayPlayers.h"
#include "server/SceneBlocks.h"

#include <algorithm>
#include <utility>

namespace enderskull {
namespace {

constexpr auto kBlockActor = static_cast<protocol::PacketId>(protocol::kFrameBlockActorPacketId);
constexpr std::size_t kMaxViewers = 256;
constexpr std::size_t kMaxOverlayBytes = 4096;
constexpr std::uint64_t kRetryTicks = 200, kChunkGrace = 40, kChunkRetry = 4;
constexpr std::uint64_t kJoinWarmup = 20, kAdd = 4, kReveal = 20, kShow = 34;

}  // namespace

void FrameDisplay::send(const endstone::Player &player, const protocol::Packet &packet)
{
    const SendScope scope(mSending);
    player.sendPacket(static_cast<int>(packet.id), packet.payload);
}

void FrameDisplay::retire(const endstone::Player &player, Entry &entry, bool restore)
{
    const auto visual = std::exchange(entry.visual, std::nullopt);
    if (!visual) {
        return;
    }
    Cleanup cleanup;
    if (restore && visual->shown) {
        cleanup.attempt([&] { send(player, {kBlockActor, entry.original}); });
    }
    cleanup.attempt([&] {
        sendDespawn(
            visual->actor.uuid, visual->actor.id, [&](const auto &packet) { send(player, packet); },
            !visual->add);
    });
    cleanup.rethrow();
}

void FrameDisplay::reset(const endstone::Player &player, Audience &audience, bool dead)
{
    Cleanup cleanup;
    audience.selection = {};
    audience.retiredOnDeath = dead;
    for (auto &[_, entry] : audience.frames) {
        cleanup.attempt([&] { retire(player, entry, dead && !entry.unloaded); });
    }
    if (!dead) {
        audience.frames.clear();
    }
    cleanup.rethrow();
}

void FrameDisplay::observe(endstone::PacketSendEvent &event, SceneBlocks &blocks)
{
    const auto id = event.getPacketId();
    const bool chunk = id == protocol::kFrameLevelChunkPacketId || id == protocol::kFrameSubChunkPacketId;
    if (mSending || event.getSubClientId() != 0 ||
        (!chunk && id != protocol::kFrameBlockActorPacketId &&
         id != static_cast<int>(protocol::PacketId::ChangeDimension))) {
        return;
    }
    const auto *player = event.getPlayer();
    if (!player || !protocol::supports(player->getGameVersion())) {
        return;
    }
    const auto address = event.getAddress();
    auto audience = mViewers.find(address);
    if (id == static_cast<int>(protocol::PacketId::ChangeDimension)) {
        if (audience != mViewers.end()) {
            if (audience->second.ready_at) {
                audience->second.ready_at = mTick + kJoinWarmup;
            }
            reset(*player, audience->second);
        }
        return;
    }
    const auto payload = event.getPayload();
    if (!chunk) {
        // Non-frame block actors never use this literal network NBT identifier.
        if (payload.find("ItemFrame") != std::string_view::npos) {
            if (const auto update = protocol::decodeFrameUpdate(payload)) {
                record(*player, address, *update, payload, &event, blocks);
            }
        }
        return;
    }
    // Names are only a negative prefilter when there is no tracked view; chunk decoding
    // still walks the exact palette/NBT boundaries and never rewrites terrain packets.
    if ((audience == mViewers.end() || audience->second.frames.empty()) &&
        payload.find("ItemFrame") == std::string_view::npos) {
        return;
    }
    const auto decoded = id == protocol::kFrameSubChunkPacketId ? protocol::decodeSubChunkFrames(payload)
                                                                : protocol::decodeLevelChunkFrames(payload);
    if (!decoded || decoded->dimension != static_cast<int>(player->getDimension().getType())) {
        return;
    }
    Cleanup cleanup;
    if (audience != mViewers.end() && audience->second.dimension == dimensionKey(player->getDimension())) {
        auto &frames = audience->second.frames;
        for (auto it = frames.begin(); it != frames.end();) {
            const auto pos = it->first;
            if (!std::ranges::any_of(decoded->coverage,
                                     [&](const auto &part) { return part.contains(pos); }) ||
                std::ranges::any_of(decoded->updates,
                                    [&](const auto &update) { return update.position == pos; })) {
                ++it;
                continue;
            }
            // The replacement snapshot overwrites the client state, so do not replay stale NBT.
            audience->second.selection.invalidate();
            blocks.invalidate(audience->second.dimension, pos);
            cleanup.attempt([&] { retire(*player, it->second, false); });
            it = frames.erase(it);
        }
    }
    for (const auto &update : decoded->updates) {
        cleanup.attempt([&] { record(*player, address, update, update.original_payload, nullptr, blocks); });
    }
    cleanup.rethrow();
}

void FrameDisplay::record(const endstone::Player &player, const endstone::SocketAddress &address,
                          const protocol::FrameUpdate &update, std::string_view original,
                          endstone::PacketSendEvent *event, SceneBlocks &blocks)
{
    const bool custom = update.skin_key && update.masked_payload && original.size() <= kMaxOverlayBytes &&
                        update.masked_payload->size() <= kMaxOverlayBytes &&
                        (isPersonaKey(*update.skin_key) || isClassicSkinKey(*update.skin_key));
    auto audience = mViewers.find(address);
    const auto &dimension = player.getDimension();
    const auto world = dimensionKey(dimension);
    blocks.invalidate(world, update.position);
    if (audience != mViewers.end() && audience->second.dimension != world) {
        reset(player, audience->second);
        audience->second.dimension = world;
    }
    if (audience == mViewers.end()) {
        if (!custom || mViewers.size() >= kMaxViewers) {
            return;
        }
        audience = mViewers.try_emplace(address, Audience{world, {}, 0, mTick}).first;
    }
    auto &frames = audience->second.frames;
    auto &selection = audience->second.selection;
    auto existing = frames.find(update.position);
    if (existing != frames.end() && (!custom || existing->second.key != *update.skin_key ||
                                     existing->second.glow != update.glow || existing->second.unloaded)) {
        selection.invalidate();
        // Even a failed retirement must not resurrect the item replaced by the incoming packet.
        auto removed = frames.extract(existing);
        retire(player, removed.mapped(), false);
        existing = frames.end();
    }
    if (!custom) {
        return;
    }
    if (existing == frames.end()) {
        if (frames.size() >= frame::Selection::kMaxFrames) {
            const auto here = player.getLocation();
            const Point eye{here.getX(), here.getY(), here.getZ()};
            const auto distance = [&](BlockPos pos) { return frame::Selection::distance(eye, pos); };
            const auto far =
                std::ranges::max_element(frames, {}, [&](const auto &pair) { return distance(pair.first); });
            if (distance(far->first) <= distance(update.position)) {
                return;
            }
            selection.invalidate();
            retire(player, far->second, true);
            frames.erase(far);
        }
        selection.invalidate();
        frames.emplace(update.position, Entry{*update.skin_key,
                                              std::string(original),
                                              *update.masked_payload,
                                              {},
                                              update.turn,
                                              update.glow,
                                              mTick});
        return;
    }
    auto &entry = existing->second;
    entry.observedAt = mTick;
    if (entry.original != original) {
        entry.original = original;
        entry.masked = *update.masked_payload;
    }
    entry.turn = update.turn;
    if (!entry.visual || !entry.visual->shown) {
        return;
    }
    auto &visual = *entry.visual;
    entry.remask = true;
    selection.wake();
    // Terrain is never rewritten. Its replacement mask is applied only after native verification.
    if (!event) {
        return;
    }
    const auto matches = [&] {
        return blocks.read(dimension, world, update.position).frameFace(entry.glow) == visual.face;
    };
    if (!matches()) {
        retire(player, entry, false);
        return;
    }
    if (visual.turn != entry.turn) {
        if (const auto mark = frame::orientationMark(visual.face, entry.turn)) {
            // Rotation and neck compensation belong to one absolute mark, never separate movement.
            send(player, protocol::previewMark(visual.actor.id, *mark));
            visual.turn = entry.turn;
            if (!matches()) {
                retire(player, entry, false);
                return;
            }
        }
    }
    event->setPayload(entry.masked);
    entry.remask = false;
}

// A single recipient's synchronous pass. These references are never retained by the selection.
struct FrameDisplay::Refresh {
    const endstone::Player &player;
    const endstone::Dimension &dimension;
    Audience &audience;
    SceneBlocks &blocks;
    AnimatedSkins &skins;
    ActorId &nextActor;
    bool spawned = false;
};

void FrameDisplay::advance(Refresh &round, BlockPos pos, Entry &entry)
{
    auto &[player, dimension, audience, blocks, skins, nextActor, spawned] = round;
    const auto inspect = [&] { return blocks.read(dimension, audience.dimension, pos); };
    const auto snapshot = inspect();
    const auto face = snapshot.frameFace(entry.glow);
    if (!face || entry.unloaded) {
        audience.selection.invalidate();
        retire(player, entry, false);
        if (!entry.unloaded && snapshot.kind == BlockKind::Unloaded &&
            mTick - entry.observedAt <= kChunkGrace) {
            entry.retryAt = mTick + kChunkRetry;
        }
        else {
            audience.frames.erase(pos);
        }
        return;
    }
    if (entry.visual && entry.visual->face != *face) {
        retire(player, entry, true);
    }
    if (!entry.visual) {
        if (spawned) {
            return;
        }
        const auto view = frame::pose(pos, *face, entry.turn);
        if (!view) {
            return;
        }
        const auto skin = skins.get(entry.key);
        if (!skin) {
            audience.selection.invalidate();
            entry.retryAt = mTick + kRetryTicks;
            return;
        }
        const WearActor actor{randomActorUuid(), nextActor++};
        auto packets = skins.spawns.worn(actor.uuid, actor.id, view->actor, skin);
        entry.visual = Visual{actor, mTick, *face, entry.turn, std::move(packets.add)};
        spawned = true;
        send(player, *packets.list);
        return;
    }
    auto &visual = *entry.visual;
    const auto id = visual.actor.id;
    const auto age = mTick - visual.born;
    if (visual.add && age >= kAdd) {
        auto add = std::exchange(visual.add, std::nullopt);
        send(player, *add);
    }
    if (!visual.revealed && age >= kReveal) {
        send(player, protocol::reveal(id));
        visual.revealed = true;
    }
    if (visual.shown ? !entry.remask : age < kShow) {
        return;
    }
    if (!visual.shown || visual.turn != entry.turn) {
        const auto mark = frame::orientationMark(*face, entry.turn);
        if (!mark) {
            return;
        }
        send(player, protocol::previewMark(id, *mark));
        visual.turn = entry.turn;
    }
    if (!visual.shown) {
        for (const auto &packet : protocol::animateSmallHead(id)) {
            send(player, packet);
        }
        static const auto expression = frame::orientationExpression();
        send(player, protocol::playAnimation(id, "animation.ender_dragon.neck_head_movement",
                                             "esk_frame_axes", expression));
    }
    // A synchronous callback during an earlier send may have invalidated this block.
    if (entry.unloaded || inspect().frameFace(entry.glow) != *face) {
        retire(player, entry, false);
        return;
    }
    visual.shown = true;
    send(player, {kBlockActor, entry.masked});
    entry.remask = false;
}

void FrameDisplay::refreshAudience(const endstone::Player &player, Audience &audience, SceneBlocks &blocks,
                                   AnimatedSkins &skins, ActorId &nextActor)
{
    if (!player.isValid()) {
        reset(player, audience);
        return;
    }
    const auto &dimension = player.getDimension();
    if (audience.dimension != dimensionKey(dimension)) {
        reset(player, audience);
        return;
    }
    if (player.isDead()) {
        if (!audience.retiredOnDeath) {
            reset(player, audience, true);
        }
        return;
    }
    audience.retiredOnDeath = false;
    const auto location = player.getLocation();
    const Point here{location.getX(), location.getY(), location.getZ()};
    auto &selection = audience.selection;
    auto &frames = audience.frames;
    Cleanup cleanup;
    selection.update(
        here, mTick,
        [&](const auto &add) {
            for (auto it = frames.begin(); it != frames.end();) {
                auto &[pos, entry] = *it;
                if (entry.unloaded || !blocks.loaded(audience.dimension, chunkPosition(pos))) {
                    cleanup.attempt([&] { retire(player, entry, false); });
                    // A packet can precede the native chunk load, but an explicit unload is final.
                    if (entry.unloaded || mTick - entry.observedAt > kChunkGrace) {
                        it = frames.erase(it);
                        continue;
                    }
                    entry.retryAt = std::max(entry.retryAt, mTick + kChunkRetry);
                }
                add(pos, entry.retryAt);
                ++it;
            }
        },
        [&](BlockPos pos) {
            if (auto it = frames.find(pos); it != frames.end()) {
                cleanup.attempt([&] { retire(player, it->second, true); });
            }
        });
    if (!selection.needsVisit(mTick)) {
        cleanup.rethrow();
        return;
    }

    Refresh round{player, dimension, audience, blocks, skins, nextActor};
    bool settled = true;
    selection.wake();
    for (const auto pos : selection.positions()) {
        auto &entry = frames.at(pos);
        if (!entry.visual || !entry.visual->shown || entry.remask) {
            settled = false;
        }
        else if (mTick % 5 != 0) {
            continue;
        }
        if (!cleanup.attempt([&] { advance(round, pos, entry); })) {
            selection.invalidate();
            entry.retryAt = mTick + kRetryTicks;
            cleanup.attempt([&] { retire(player, entry, !entry.unloaded); });
        }
    }
    if (settled && !round.spawned) {
        selection.settle();
    }
    cleanup.rethrow();
}

void FrameDisplay::refresh(DisplayPlayers &players, SceneBlocks &blocks, AnimatedSkins &skins,
                           ActorId &nextActor)
{
    ++mTick;
    if (mViewers.empty()) {
        return;
    }
    const auto ready = [this](const Audience &audience) {
        return !audience.frames.empty() && audience.ready_at && mTick >= audience.ready_at;
    };
    std::size_t active = 0;
    std::erase_if(mViewers, [&](const auto &pair) {
        const auto &audience = pair.second;
        active += ready(audience);
        return !audience.ready_at && mTick - audience.created > 300;
    });
    if (!active) {
        return;
    }
    const auto round = blocks.beginRound(active > 1);
    Cleanup refresh;
    for (const auto *player : players.online()) {
        if (const auto it = mViewers.find(player->getAddress()); it != mViewers.end() && ready(it->second)) {
            refresh.attempt([&] { refreshAudience(*player, it->second, blocks, skins, nextActor); });
        }
    }
    refresh.rethrow();
}

void FrameDisplay::unload(std::string_view dimension, ChunkPos chunk)
{
    for (auto &[_, audience] : mViewers) {
        if (audience.dimension != dimension) {
            continue;
        }
        for (auto &[pos, entry] : audience.frames) {
            if (chunkPosition(pos) == chunk) {
                entry.unloaded = true;
                audience.selection.invalidate();
            }
        }
    }
}

void FrameDisplay::forget(const endstone::Player &player)
{
    mViewers.erase(player.getAddress());
}

void FrameDisplay::join(const endstone::Player &player)
{
    if (!protocol::supports(player.getGameVersion())) {
        return;
    }
    const auto address = player.getAddress();
    auto it = mViewers.find(address);
    if (it == mViewers.end()) {
        if (mViewers.size() >= kMaxViewers) {
            return;
        }
        it = mViewers.try_emplace(address, Audience{dimensionKey(player.getDimension()), {}}).first;
    }
    it->second.ready_at = mTick + kJoinWarmup;
}

void FrameDisplay::clear(endstone::Server &server)
{
    Cleanup cleanup;
    for (const auto *player : server.getOnlinePlayers()) {
        if (const auto it = mViewers.find(player->getAddress()); it != mViewers.end()) {
            for (auto &[_, entry] : it->second.frames) {
                cleanup.attempt([&] { retire(*player, entry, !entry.unloaded); });
            }
        }
    }
    mViewers.clear();
    cleanup.rethrow();
}

}  // namespace enderskull
