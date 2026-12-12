#include "display/StandView.h"

#include "display/AnimatedSkins.h"
#include "display/SceneSafety.h"
#include "display/StandAnimation.h"
#include "display/StandFit.h"
#include "platform/Crypto.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace enderskull {
namespace {

using namespace standprobe;

constexpr std::size_t kMaxHeads = 16;
constexpr std::uint64_t kJoinWarmup = 20, kPreload = 4, kReveal = 20, kAttach = 30, kShow = 34;
constexpr std::uint64_t kRetryTicks = 200;

bool supported(const StandSample &sample)
{
    return sample.root && sample.root->pitch == 0.0F && sample.metadata.scale == 1.0F &&
           sample.metadata.pose && motion::preset(*sample.metadata.pose);
}

}  // namespace

void StandView::join(std::uint64_t tick) noexcept
{
    mReadyAt = tick + kJoinWarmup;
}

bool StandView::expired(std::uint64_t tick) const noexcept
{
    return !mReadyAt && tick - mLastPacket > kRetryTicks;
}

std::uint64_t StandView::nextWake() const noexcept
{
    const auto next = mReadyAt ? std::max(mReadyAt, mNext) : mLastPacket + kRetryTicks + 1;
    return std::min(next, mTrace.nextExpiry());
}

bool StandView::due(std::uint64_t tick) const noexcept
{
    return mReadyAt && tick >= mReadyAt && tick >= mNext;
}

std::uint64_t StandView::Entry::deadline() const noexcept
{
    if (!visual) {
        return retryAt;
    }
    if (visual->add) {
        return visual->born + kPreload;
    }
    if (!visual->revealed) {
        return visual->born + kReveal;
    }
    if (!visual->attached) {
        return visual->born + kAttach;
    }
    return std::min(visual->hurtExpiry, visual->shown ? kNever : visual->born + kShow);
}

void StandView::schedule() noexcept
{
    mNext = kNever;
    for (const auto &[_, entry] : mEntries) {
        mNext = std::min(mNext, entry.deadline());
    }
}

void StandView::retire(Entry &entry, bool restore, const Send &send, Cleanup &cleanup)
{
    const auto visual = std::exchange(entry.visual, std::nullopt);
    if (!visual || !send) {
        return;
    }
    if (visual->attached) {
        cleanup.attempt([&] { send(protocol::previewLink(visual->carrier, visual->actor.id, false)); });
    }
    cleanup.attempt([&] { sendDespawn(visual->actor.uuid, visual->actor.id, send, !visual->add); });
    if (restore && visual->shown) {
        cleanup.attempt([&] { send({protocol::PacketId::MobArmorEquipment, entry.slot.original}); });
    }
}

void StandView::sync(std::uint64_t tick, Visual &visual, const StandSample &sample, const Send &send)
{
    // Stay ahead of the vanilla carrier packet. A timer is needed only to end an interrupted hit.
    const auto yaw = sample.root->yaw;
    if (yaw != visual.yaw && std::remainder(yaw - visual.yaw, 360.0F) != 0.0F) {
        send(protocol::previewYaw(visual.actor.id, yaw));
        visual.yaw = yaw;
    }
    if (visual.hurtSequence != sample.hurt_sequence) {
        visual.hurtSequence = sample.hurt_sequence;
        visual.hurtExpiry = sample.hurt_sequence ? tick + 3 : kNever;
    }
    const auto hurt = visual.hurtExpiry != kNever && tick < visual.hurtExpiry
                          ? std::clamp(sample.metadata.hurt.value_or(0), 0, 20)
                          : 0;
    if (!hurt) {
        visual.hurtExpiry = kNever;
    }
    const auto mark = frameMark(*sample.metadata.pose, hurt, 0.0F);
    if (visual.marker != mark) {
        send(protocol::previewMark(visual.actor.id, mark));
        visual.marker = mark;
    }
}

std::optional<std::string> StandView::observe(std::uint64_t tick, int id, std::string_view payload,
                                              const Send &send)
{
    mLastPacket = tick;
    mTrace.advanceTo(tick);
    if (id == MobArmorEquipment && !mEntries.empty()) {
        if (const auto runtime = protocol::armorOwnerRuntimeId(payload)) {
            const auto it = mEntries.find(*runtime);
            if (it != mEntries.end() && payload == it->second.slot.original) {
                // Only an exact match of the complete validated descriptor may bypass decoding.
                const auto &head = it->second;
                return head.visual && head.visual->shown ? std::optional(head.slot.hidden_head)
                                                         : std::nullopt;
            }
        }
    }
    mTrace.feed(id, payload);
    std::optional<std::string> replacement;
    Cleanup cleanup;
    bool changed = false;
    for (auto &record : mTrace.take()) {
        auto it = mEntries.find(record.runtime);
        if (record.kind == EventKind::Reset) {
            for (auto &[_, entry] : mEntries) {
                retire(entry, false, send, cleanup);
            }
            mEntries.clear();
            changed = true;
            if (mReadyAt) {
                join(tick);
            }
        }
        else if (record.kind == EventKind::Remove) {
            if (it != mEntries.end()) {
                retire(it->second, false, send, cleanup);
                mEntries.erase(it);
                changed = true;
            }
        }
        else if (record.kind == EventKind::Head) {
            if (it != mEntries.end() && (!record.equipment || it->second.slot.key != record.equipment->key)) {
                retire(it->second, !record.head, send, cleanup);
                mEntries.erase(it);
                it = mEntries.end();
                changed = true;
            }
            if (!record.equipment) {
                continue;
            }
            if (it == mEntries.end()) {
                if (mEntries.size() < kMaxHeads) {
                    mEntries.emplace(record.runtime, Entry{std::move(*record.equipment)});
                    changed = true;
                }
            }
            else {
                auto &head = it->second;
                head.slot = std::move(*record.equipment);
                if (!record.before_spawn && id == MobArmorEquipment && head.visual && head.visual->shown) {
                    replacement = head.slot.hidden_head;
                }
            }
        }
        else if (it != mEntries.end()) {
            auto &entry = it->second;
            const auto before = entry.deadline();
            const auto sample = mTrace.sample(record.runtime);
            if (!sample || !supported(*sample)) {
                retire(entry, true, send, cleanup);
                entry.retryAt = kNever;  // A new carrier sample, not polling, makes this eligible again.
            }
            else if (!entry.visual) {
                if (entry.retryAt == kNever) {
                    entry.retryAt = 0;
                }
            }
            else if (sample->unique != entry.visual->carrier) {
                retire(entry, true, send, cleanup);
            }
            else if (send && entry.visual->attached) {
                if (!cleanup.attempt([&] { sync(tick, *entry.visual, *sample, send); })) {
                    retire(entry, true, send, cleanup);
                    entry.retryAt = tick + kRetryTicks;
                }
            }
            changed |= before != entry.deadline();
        }
    }
    if (changed) {
        schedule();
    }
    cleanup.rethrow();
    return replacement;
}

void StandView::refresh(std::uint64_t tick, AnimatedSkins &skins, ActorId &nextActor, const Send &send)
{
    if (!due(tick)) {
        return;
    }
    Cleanup cleanup;
    bool spawned = false;
    for (auto &[runtime, entry] : mEntries) {
        if (entry.deadline() > tick || (spawned && !entry.visual)) {
            continue;
        }
        const auto sample = mTrace.sample(runtime);
        if (!sample || !supported(*sample)) {
            retire(entry, true, send, cleanup);
            entry.retryAt = kNever;
            continue;
        }
        if (entry.visual && entry.visual->carrier != sample->unique) {
            retire(entry, true, send, cleanup);
            continue;
        }
        const bool success = cleanup.attempt([&] {
            if (!entry.visual) {
                const auto skin = skins.get(entry.slot.key);
                if (!skin) {
                    entry.retryAt = tick + kRetryTicks;
                    return;
                }
                const auto &root = *sample->root;
                const WearPose origin{{root.position[0],
                                       root.position[1] + kStandSeatHeight + kNeutralFitLift,
                                       root.position[2]},
                                      0.0F,
                                      root.yaw};
                const WearActor actor{randomActorUuid(), nextActor++};
                auto packets = skins.spawns.worn(actor.uuid, actor.id, origin, skin);
                entry.visual = Visual{actor, tick, root.yaw, sample->unique, std::move(packets.add)};
                spawned = true;
                send(*packets.list);
                return;
            }
            auto &visual = *entry.visual;
            const auto id = visual.actor.id;
            const auto age = tick - visual.born;
            if (visual.add) {
                // A failing send may already have reached the client.
                auto add = std::exchange(visual.add, std::nullopt);
                send(*add);
                return;
            }
            if (age >= kReveal && !visual.revealed) {
                send(protocol::reveal(id));
                visual.revealed = true;
            }
            if (age >= kAttach && !visual.attached) {
                send(protocol::previewPlayerSeat(id, {0, kStandSeatHeight + kNeutralFitLift, 0}));
                visual.attached = true;
                send(protocol::previewLink(visual.carrier, id, true));
            }
            if (visual.attached && age >= kShow && !visual.shown) {
                for (const auto &packet : protocol::animatePersonaHead(id)) {
                    send(packet);
                }
                sync(tick, visual, *sample, send);
                static const auto expression = framePoseExpression();
                send(protocol::playAnimation(id, "animation.ender_dragon.neck_head_movement",
                                             "esk_stand_axes", expression));
                visual.shown = true;
                send({protocol::PacketId::MobArmorEquipment, entry.slot.hidden_head});
            }
            else if (visual.attached) {
                sync(tick, visual, *sample, send);
            }
        });
        if (!success) {
            retire(entry, true, send, cleanup);
            entry.retryAt = tick + kRetryTicks;
        }
    }
    schedule();
    cleanup.rethrow();
}

void StandView::clear(const Send &send)
{
    Cleanup cleanup;
    for (auto &[_, entry] : mEntries) {
        retire(entry, true, send, cleanup);
    }
    *this = {};
    cleanup.rethrow();
}

}  // namespace enderskull
