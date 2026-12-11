#pragma once

#include "world/HeadRows.h"

#include <map>

namespace enderskull {

struct HeadActor {
    ActorId id;
    std::uint64_t reveal_frame;
    std::optional<ActorUuid> list_entry;
    std::uint64_t animate_frame = 0;
};

class HeadView {
  public:
    template <typename Spawn, typename Reveal, typename Remove, typename Animate = decltype([](ActorId) {})>
    void refresh(const NearbyHeads &nearby, ActorId &next_actor, std::uint64_t frame, Spawn spawn,
                 Reveal reveal, Remove remove, Animate animate = {})
    {
        // Reconcile old actors first. A removed head must never get a queued reveal.
        for (auto it = mShown.begin(); it != mShown.end();) {
            auto &[pos, entry] = *it;
            const auto desired = nearby.find(pos);
            if (desired == nearby.end() || desired->second != entry.head) {
                remove(entry.actor);
                it = mShown.erase(it);
                continue;
            }
            if (!entry.visible && frame >= entry.actor.reveal_frame) {
                reveal(entry.actor.id);
                entry.visible = true;
            }
            if (entry.visible && entry.actor.animate_frame && frame >= entry.actor.animate_frame) {
                animate(entry.actor.id);
                entry.actor.animate_frame = 0;
            }
            ++it;
        }

        for (const auto &[pos, head] : nearby) {
            if (mShown.contains(pos)) {
                continue;
            }
            const auto actor_id = next_actor++;
            if (auto actor = spawn(actor_id, pos, head)) {
                mShown.emplace(pos, Entry{head, *actor});
            }
        }
    }

    template <typename Remove> void clear(Remove remove)
    {
        for (const auto &[pos, entry] : mShown) {
            remove(entry.actor);
        }
        mShown.clear();
    }

  private:
    struct Entry {
        Head head;
        HeadActor actor;
        bool visible = false;
    };

    std::map<BlockPos, Entry> mShown;
};

}  // namespace enderskull
