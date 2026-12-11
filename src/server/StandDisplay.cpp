#include "server/StandDisplay.h"

#include "display/AnimatedSkins.h"
#include "display/StandAnimation.h"
#include "display/StandFit.h"
#include "platform/Crypto.h"
#include "server/SceneSafety.h"

#include <utility>

namespace enderskull {
namespace {

using namespace standprobe;

constexpr std::size_t kMaxViewers = 256, kMaxHeadsPerViewer = 16;
constexpr std::uint64_t kJoinWarmup = 20, kPreloadTicks = 4;
constexpr std::uint64_t kRevealAt = 20, kAttachAt = 30, kShowAt = 34;

bool supported(const StandSample &sample)
{
    return sample.root && sample.root->pitch == 0.0F && sample.metadata.scale == 1.0F &&
           sample.metadata.pose && motion::preset(*sample.metadata.pose);
}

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

void StandDisplay::send(const endstone::Player &player, const protocol::Packet &packet)
{
    const SendScope scope(mSending);
    player.sendPacket(static_cast<int>(packet.id), packet.payload);
}

void StandDisplay::equipment(const endstone::Player &player, std::string_view payload)
{
    send(player, {protocol::PacketId::MobArmorEquipment, std::string(payload)});
}

void StandDisplay::retire(const endstone::Player *player, Entry &entry, bool restore)
{
    const auto visual = std::exchange(entry.visual, std::nullopt);
    if (!visual || !player) {
        return;
    }
    Cleanup cleanup;
    if (visual->attached) {
        cleanup.attempt(
            [&] { send(*player, protocol::previewLink(visual->carrier, visual->actor.id, false)); });
    }
    for (const auto &packet : protocol::despawnAvatar(visual->actor.uuid, visual->actor.id)) {
        if (!visual->spawn_packet || packet.id != protocol::PacketId::RemoveActor) {
            cleanup.attempt([&] { send(*player, packet); });
        }
    }
    if (restore && visual->shown) {
        cleanup.attempt([&] { equipment(*player, entry.slot.original); });
    }
    cleanup.rethrow();
}

void StandDisplay::sync(const endstone::Player &player, Visual &visual, const StandSample &sample)
{
    // Send pose/hit data from the carrier's outbound event, before Endstone appends the carrier packet.
    // The player sees them in one ordered batch; no scheduler tick is inserted between them.
    const auto yaw = sample.root->yaw;
    if (std::remainder(yaw - visual.yaw, 360.0F) != 0.0F) {
        visual.yaw = yaw;
        send(player, protocol::previewYaw(visual.actor.id, yaw));
    }
    if (visual.hurt_sequence != sample.hurt_sequence) {
        visual.hurt_sequence = sample.hurt_sequence;
        visual.hurt_seen = mTick;
    }
    const auto hurt = visual.hurt_sequence && mTick - visual.hurt_seen <= 2
                          ? std::clamp(sample.metadata.hurt.value_or(0), 0, 20)
                          : 0;
    const auto mark = frameMark(*sample.metadata.pose, hurt, 0.0F);
    if (visual.marker != mark) {
        visual.marker = mark;
        send(player, protocol::previewMark(visual.actor.id, mark));
    }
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
    auto &audience = it->second;
    audience.last_packet = mTick;
    audience.trace.feed(id, event.getPayload());
    auto *player = event.getPlayer();  // May be absent for initial packets before PlayerJoin.
    for (auto &record : audience.trace.take()) {
        auto entry = audience.entries.find(record.runtime);
        if (record.kind == EventKind::Reset) {
            for (auto &[_, head] : audience.entries) {
                retire(player, head, false);
            }
            audience.entries.clear();
            if (audience.ready_at) {
                audience.ready_at = mTick + kJoinWarmup;
            }
        }
        else if (record.kind == EventKind::Remove) {
            if (entry != audience.entries.end()) {
                retire(player, entry->second, false);
                audience.entries.erase(entry);
            }
        }
        else if (record.kind == EventKind::Head) {
            if (entry != audience.entries.end() &&
                (!record.equipment || entry->second.slot.key != record.equipment->key)) {
                retire(player, entry->second, !record.head);
                audience.entries.erase(entry);
                entry = audience.entries.end();
            }
            if (!record.equipment) {
                continue;
            }
            if (entry == audience.entries.end()) {
                if (audience.entries.size() < kMaxHeadsPerViewer) {
                    audience.entries.emplace(record.runtime, Entry{std::move(*record.equipment)});
                }
            }
            else {
                auto &head = entry->second;
                head.slot = std::move(*record.equipment);
                if (!record.before_spawn && id == MobArmorEquipment && head.visual && head.visual->shown) {
                    event.setPayload(head.slot.hidden_head);
                }
            }
        }
        else if (player && entry != audience.entries.end() && entry->second.visual) {
            auto &head = entry->second;
            const auto sample = audience.trace.sample(record.runtime);
            if (!sample || sample->unique != head.visual->carrier || !supported(*sample)) {
                retire(player, head, true);
            }
            else if (head.visual->attached) {
                sync(*player, *head.visual, *sample);
            }
        }
    }
}

void StandDisplay::refreshAudience(const endstone::Player &player, Audience &audience, AnimatedSkins &skins,
                                   ActorId &nextActor)
{
    audience.last_packet = mTick;
    // AddActor and equipment can arrive while the client is still creating the world.
    if (!audience.ready_at || mTick < audience.ready_at) {
        return;
    }
    bool spawned = false;
    for (auto &[runtime, entry] : audience.entries) {
        const auto sample = audience.trace.sample(runtime);
        if (!sample || !supported(*sample)) {
            retire(&player, entry, true);
            continue;
        }
        if (!entry.visual) {
            if (!spawned && !entry.missing_skin) {
                const auto skin = skins.get(entry.slot.key);
                if (!skin) {
                    entry.missing_skin = true;
                    continue;  // Leave the vanilla item visible on invalid or missing data.
                }
                const auto &root = *sample->root;
                const WearPose origin{{root.position[0],
                                       root.position[1] + kStandSeatHeight + kNeutralFitLift,
                                       root.position[2]},
                                      0.0F,
                                      root.yaw};
                const WearActor actor{randomActorUuid(), nextActor++};
                entry.visual = Visual{actor, mTick, root.yaw, sample->unique};
                auto packets = protocol::spawnWornPersona(actor.uuid, actor.id, origin, *skin);
                entry.visual->spawn_packet = std::move(packets[1]);
                send(player, packets[0]);  // Give the PlayerList skin its own preload window.
                spawned = true;            // One large skin per recipient per tick.
            }
            continue;
        }
        auto &visual = *entry.visual;
        if (visual.carrier != sample->unique) {
            retire(&player, entry, true);
            continue;
        }
        const auto age = mTick - visual.born;
        if (visual.spawn_packet) {
            if (age >= kPreloadTicks) {
                send(player, *visual.spawn_packet);
                visual.spawn_packet.reset();
            }
            continue;
        }
        if (age >= kRevealAt && !visual.revealed) {
            // On a cold client, playing the stock tracks while invisible can leave them unevaluated.
            send(player, protocol::reveal(visual.actor.id));  // Still 0.002 scale until the head track.
            visual.revealed = true;
        }
        if (age >= kAttachAt && !visual.attached) {
            send(player,
                 protocol::previewPlayerSeat(visual.actor.id, {0, kStandSeatHeight + kNeutralFitLift, 0}));
            send(player, protocol::previewLink(visual.carrier, visual.actor.id, true));
            visual.attached = true;
        }
        if (visual.attached && age >= kShowAt && !visual.shown) {
            for (const auto &packet : protocol::animatePersonaHead(visual.actor.id)) {
                send(player, packet);
            }
            sync(player, visual, *sample);
            static const auto expression = framePoseExpression();
            send(player, protocol::playAnimation(visual.actor.id, "animation.ender_dragon.neck_head_movement",
                                                 "esk_stand_axes", expression));
            visual.shown = true;
            equipment(player, entry.slot.hidden_head);  // Keep the original head until the swap.
        }
        else if (visual.attached) {
            sync(player, visual, *sample);  // Also expire an interrupted hurt countdown.
        }
    }
}

void StandDisplay::refresh(endstone::Server &server, AnimatedSkins &skins, ActorId &nextActor)
{
    ++mTick;
    if (mViewers.empty()) {
        return;
    }
    for (auto &[_, audience] : mViewers) {
        audience.trace.nextTick();
    }
    for (const auto *player : server.getOnlinePlayers()) {
        if (const auto it = mViewers.find(player->getAddress());
            it != mViewers.end() && protocol::supports(player->getGameVersion())) {
            refreshAudience(*player, it->second, skins, nextActor);
        }
    }
    std::erase_if(mViewers, [&](const auto &entry) { return mTick - entry.second.last_packet > 200; });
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
        it->second.ready_at = mTick + kJoinWarmup;
    }
}

void StandDisplay::clear(endstone::Server &server)
{
    Cleanup cleanup;
    for (const auto *player : server.getOnlinePlayers()) {
        if (const auto it = mViewers.find(player->getAddress()); it != mViewers.end()) {
            for (auto &[_, entry] : it->second.entries) {
                cleanup.attempt([&] { retire(player, entry, true); });
            }
        }
    }
    mViewers.clear();
    cleanup.rethrow();
}

}  // namespace enderskull
