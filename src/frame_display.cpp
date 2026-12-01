#include "frame_display.h"

#include "animated_skin.h"
#include "chunk_cache.h"
#include "frame_pose.h"

#include <span>

namespace enderskull {
namespace {

constexpr auto kBlockActor = static_cast<protocol::PacketId>(protocol::kFrameBlockActorPacketId);
constexpr std::size_t kMaxViewers = 256, kMaxFrames = 128, kMaxVisible = 16;
constexpr std::size_t kMaxOverlayBytes = 4096;
constexpr float kRadius = 32.0F;
constexpr std::uint64_t kJoinWarmup = 20, kAdd = 4, kReveal = 20, kShow = 34;

std::string dimensionKey(const endstone::Dimension &dimension)
{
    return dimension.getLevel().getName() + ':' + dimension.getName();
}

std::optional<int> frameFace(const endstone::Dimension &dimension, BlockPos pos, bool glow)
{
    const auto block = dimension.getBlockAt(pos.x, pos.y, pos.z);
    if (!block || block->getType() != (glow ? "minecraft:glow_frame" : "minecraft:frame")) {
        return std::nullopt;
    }
    const auto data = block->getData();
    if (!data) {
        return std::nullopt;
    }
    const auto states = data->getBlockStates();
    for (const auto *name : {"facing_direction", "minecraft:facing_direction"}) {
        if (const auto it = states.find(name); it != states.end()) {
            if (const auto *value = std::get_if<int>(&it->second); value && *value >= 0 && *value < 6) {
                return *value;
            }
        }
    }
    return std::nullopt;
}

}  // namespace

void FrameDisplay::send(const endstone::Player &player, const protocol::Packet &packet)
{
    const struct Restore {
        bool &flag;
        bool previous;
        ~Restore()
        {
            flag = previous;
        }
    } restore{sending_, std::exchange(sending_, true)};
    player.sendPacket(static_cast<int>(packet.id), packet.payload);
}

void FrameDisplay::retire(const endstone::Player &player, Entry &entry, bool restore)
{
    const auto visual = std::exchange(entry.visual, std::nullopt);
    if (!visual) {
        return;
    }
    if (restore && visual->shown) {
        send(player, {kBlockActor, entry.original});
    }
    for (const auto &packet : protocol::despawnAvatar(visual->actor.uuid, visual->actor.id)) {
        if (!visual->add || packet.id != protocol::PacketId::RemoveActor) {
            send(player, packet);
        }
    }
}

void FrameDisplay::observe(endstone::PacketSendEvent &event)
{
    const auto id = event.getPacketId();
    const bool chunk = id == protocol::kFrameLevelChunkPacketId || id == protocol::kFrameSubChunkPacketId;
    if (sending_ || event.getSubClientId() != 0 ||
        (!chunk && id != protocol::kFrameBlockActorPacketId &&
         id != static_cast<int>(protocol::PacketId::ChangeDimension))) {
        return;
    }
    const auto *player = event.getPlayer();
    if (!player || !protocol::supports(player->getGameVersion())) {
        return;
    }
    const auto address = event.getAddress();
    auto audience = viewers_.find(address);
    if (id == static_cast<int>(protocol::PacketId::ChangeDimension)) {
        if (audience != viewers_.end()) {
            for (auto &[_, entry] : audience->second.frames) {
                retire(*player, entry, false);
            }
            audience->second.frames.clear();
            if (audience->second.ready_at) {
                audience->second.ready_at = tick_ + kJoinWarmup;
            }
        }
        return;
    }
    const auto payload = event.getPayload();
    if (!chunk) {
        // Non-frame block actors never use this literal network NBT identifier.
        if (payload.find("ItemFrame") != std::string_view::npos) {
            if (const auto update = protocol::decodeFrameUpdate(payload)) {
                record(*player, address, *update, payload, &event);
            }
        }
        return;
    }
    // Names are only a negative prefilter when there is no tracked view; chunk decoding
    // still walks the exact palette/NBT boundaries and never rewrites terrain packets.
    if ((audience == viewers_.end() || audience->second.frames.empty()) &&
        payload.find("ItemFrame") == std::string_view::npos) {
        return;
    }
    const auto decoded = id == protocol::kFrameSubChunkPacketId ? protocol::decodeSubChunkFrames(payload)
                                                                : protocol::decodeLevelChunkFrames(payload);
    if (!decoded || decoded->dimension != static_cast<int>(player->getDimension().getType())) {
        return;
    }
    if (audience != viewers_.end() && audience->second.dimension == dimensionKey(player->getDimension())) {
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
            retire(*player, it->second, false);
            it = frames.erase(it);
        }
    }
    for (const auto &update : decoded->updates) {
        record(*player, address, update, update.original_payload, nullptr);
    }
}

void FrameDisplay::record(const endstone::Player &player, const endstone::SocketAddress &address,
                          const protocol::FrameUpdate &update, std::string_view original,
                          endstone::PacketSendEvent *event)
{
    const bool custom = update.skin_key && update.masked_payload && original.size() <= kMaxOverlayBytes &&
                        update.masked_payload->size() <= kMaxOverlayBytes &&
                        (isPersonaKey(*update.skin_key) || isClassicSkinKey(*update.skin_key));
    auto audience = viewers_.find(address);
    const auto world = dimensionKey(player.getDimension());
    if (audience != viewers_.end() && audience->second.dimension != world) {
        for (auto &[_, entry] : audience->second.frames) {
            retire(player, entry, false);
        }
        audience->second.frames.clear();
        audience->second.dimension = world;
    }
    if (audience == viewers_.end()) {
        if (!custom || viewers_.size() >= kMaxViewers) {
            return;
        }
        audience = viewers_.try_emplace(address, Audience{world, {}, 0, tick_}).first;
    }
    auto &frames = audience->second.frames;
    auto existing = frames.find(update.position);
    if (existing != frames.end() && (!custom || existing->second.key != *update.skin_key ||
                                     existing->second.glow != update.glow || existing->second.unloaded)) {
        retire(player, existing->second, false);  // The incoming authoritative item replaces our old view.
        frames.erase(existing);
        existing = frames.end();
    }
    if (!custom) {
        return;
    }
    if (existing == frames.end()) {
        if (frames.size() >= kMaxFrames) {
            const auto here = player.getLocation();
            const Point eye{here.getX(), here.getY(), here.getZ()};
            const auto distance = [&](BlockPos p) {
                return distanceSquared(
                    eye, {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)});
            };
            const auto far =
                std::ranges::max_element(frames, {}, [&](const auto &pair) { return distance(pair.first); });
            if (distance(far->first) <= distance(update.position)) {
                return;
            }
            retire(player, far->second, true);
            frames.erase(far);
        }
        frames.emplace(update.position, Entry{*update.skin_key,
                                              std::string(original),
                                              *update.masked_payload,
                                              {},
                                              update.turn,
                                              update.glow});
        return;
    }
    auto &entry = existing->second;
    entry.original = original;
    entry.masked = *update.masked_payload;
    entry.turn = update.turn;
    if (entry.visual && entry.visual->shown) {
        auto &visual = *entry.visual;
        if (visual.turn != entry.turn) {
            if (const auto mark = frame::orientationMark(visual.face, entry.turn)) {
                // The clip applies rotation and neck compensation from this one mark; moving the
                // actor separately would interpolate the pivot against a different rotation step.
                send(player, protocol::previewMark(visual.actor.id, *mark));
                visual.turn = entry.turn;
            }
        }
        entry.remask = event == nullptr;
        if (event) {
            event->setPayload(entry.masked);
        }
    }
}

void FrameDisplay::refreshAudience(const endstone::Player &player, Audience &audience, const Store &store,
                                   const ChunkCache &chunks, ActorId &next_actor)
{
    const auto &dimension = player.getDimension();
    const auto location = player.getLocation();
    const Point here{location.getX(), location.getY(), location.getZ()};
    if (!player.isValid() || audience.dimension != dimensionKey(dimension)) {
        for (auto &[_, entry] : audience.frames) {
            retire(player, entry, false);
        }
        audience.frames.clear();
        return;
    }
    if (player.isDead()) {
        for (auto &[_, entry] : audience.frames) {
            retire(player, entry, !entry.unloaded);
        }
        return;
    }
    struct Candidate {
        BlockPos pos;
        Entry *entry;
        float distance;
    };
    std::array<Candidate, kMaxFrames> nearby;
    std::size_t count = 0;
    for (auto it = audience.frames.begin(); it != audience.frames.end();) {
        const auto pos = it->first;
        auto &entry = it->second;
        const Point center{static_cast<float>(pos.x) + 0.5F, static_cast<float>(pos.y) + 0.5F,
                           static_cast<float>(pos.z) + 0.5F};
        const auto d = distanceSquared(here, center);
        if (entry.unloaded || !chunks.contains(audience.dimension, chunkPosition(pos))) {
            retire(player, entry, false);
            it = audience.frames.erase(it);
            continue;
        }
        if (d <= kRadius * kRadius && !entry.unavailable) {
            nearby[count++] = {pos, &entry, d};
        }
        else {
            retire(player, entry, true);
        }
        ++it;
    }
    // Rank only the visible prefix, preserving reproducible selection at equal distances.
    const std::span candidates(nearby.data(), count);
    const auto visible = std::min(count, kMaxVisible);
    const auto rank = [](const Candidate &candidate) { return std::pair{candidate.distance, candidate.pos}; };
    if (count == visible) {
        std::ranges::sort(candidates, {}, rank);
    }
    else {
        std::ranges::partial_sort(candidates, candidates.begin() + visible, {}, rank);
    }
    for (const auto &candidate : candidates.subspan(visible)) {
        retire(player, *candidate.entry, true);
    }

    bool spawned = false;
    for (const auto &[pos, selected, _] : candidates.first(visible)) {
        auto &entry = *selected;
        const bool recheck = !entry.visual || !entry.visual->shown || tick_ % 5 == 0;
        const auto face = recheck ? frameFace(dimension, pos, entry.glow) : std::optional(entry.visual->face);
        if (!face) {
            retire(player, entry, false);
            audience.frames.erase(pos);
            continue;
        }
        if (entry.visual && entry.visual->face != *face) {
            retire(player, entry, true);
        }
        if (!entry.visual) {
            if (spawned) {
                continue;
            }
            const auto view = frame::pose(pos, *face, entry.turn);
            if (!view) {
                continue;
            }
            const auto skin = loadAnimatedSkin(store, entry.key);
            if (!skin) {
                entry.unavailable =
                    true;  // Unknown, legacy-cropped, or unsupported skin: retain the real item.
                continue;
            }
            const WearActor actor{randomActorUuid(), next_actor++};
            auto packets = protocol::spawnWornPersona(actor.uuid, actor.id, view->actor, *skin);
            entry.visual = Visual{actor, tick_, *face, entry.turn, std::move(packets[1])};
            send(player, packets[0]);
            spawned = true;
            continue;
        }
        auto &visual = *entry.visual;
        const auto id = visual.actor.id;
        const auto age = tick_ - visual.born;
        if (visual.add && age >= kAdd) {
            send(player, *visual.add);
            visual.add.reset();
        }
        if (!visual.revealed && age >= kReveal) {
            send(player, protocol::reveal(id));
            visual.revealed = true;
        }
        if (!visual.shown && age >= kShow) {
            const auto mark = frame::orientationMark(*face, entry.turn);
            if (!mark) {
                continue;
            }
            send(player, protocol::previewMark(id, *mark));
            for (const auto &packet : protocol::animateSmallHead(id)) {
                send(player, packet);
            }
            static const auto expression = frame::orientationExpression();
            send(player, protocol::playAnimation(id, "animation.ender_dragon.neck_head_movement",
                                                 "esk_frame_axes", expression));
            send(player, {kBlockActor, entry.masked});
            visual.turn = entry.turn;
            visual.shown = true;
            entry.remask = false;
        }
        else if (visual.shown && std::exchange(entry.remask, false)) {
            send(player, {kBlockActor, entry.masked});
        }
    }
}

void FrameDisplay::refresh(endstone::Server &server, const Store &store, const ChunkCache &chunks,
                           ActorId &next_actor)
{
    ++tick_;
    if (viewers_.empty()) {
        return;
    }
    const auto ready = [this](const Audience &audience) {
        return !audience.frames.empty() && audience.ready_at && tick_ >= audience.ready_at;
    };
    bool active = false;
    std::erase_if(viewers_, [&](const auto &pair) {
        const auto &audience = pair.second;
        active = active || ready(audience);
        return !audience.ready_at && tick_ - audience.created > 300;
    });
    if (!active) {
        return;
    }
    for (const auto *player : server.getOnlinePlayers()) {
        if (const auto it = viewers_.find(player->getAddress()); it != viewers_.end() && ready(it->second)) {
            refreshAudience(*player, it->second, store, chunks, next_actor);
        }
    }
}

void FrameDisplay::unload(std::string_view dimension, ChunkPos chunk)
{
    for (auto &[_, audience] : viewers_) {
        if (audience.dimension != dimension) {
            continue;
        }
        for (auto &[pos, entry] : audience.frames) {
            if (chunkPosition(pos) == chunk) {
                entry.unloaded = true;
            }
        }
    }
}

void FrameDisplay::forget(const endstone::Player &player)
{
    viewers_.erase(player.getAddress());
}

void FrameDisplay::join(const endstone::Player &player)
{
    if (!protocol::supports(player.getGameVersion())) {
        return;
    }
    const auto address = player.getAddress();
    auto it = viewers_.find(address);
    if (it == viewers_.end()) {
        if (viewers_.size() >= kMaxViewers) {
            return;
        }
        it = viewers_.try_emplace(address, Audience{dimensionKey(player.getDimension()), {}}).first;
    }
    it->second.ready_at = tick_ + kJoinWarmup;
}

void FrameDisplay::clear(endstone::Server &server)
{
    for (const auto *player : server.getOnlinePlayers()) {
        if (const auto it = viewers_.find(player->getAddress()); it != viewers_.end()) {
            for (auto &[_, entry] : it->second.frames) {
                retire(*player, entry, !entry.unloaded);
            }
        }
    }
    viewers_.clear();
}

}  // namespace enderskull
