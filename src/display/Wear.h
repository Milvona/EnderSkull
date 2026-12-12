#pragma once

#include "world/Head.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace enderskull {

struct WearPose {
    Point origin;
    float pitch;
    float yaw;
};

[[nodiscard]] inline std::optional<WearPose> wearPose(Point feet, float pitch, float yaw)
{
    if (!std::isfinite(feet.x) || !std::isfinite(feet.y) || !std::isfinite(feet.z) || !std::isfinite(pitch) ||
        !std::isfinite(yaw)) {
        return std::nullopt;
    }
    feet.y += 1.5F;  // Standing neck pivot; this is not the wire height offset.
    return WearPose{feet, std::clamp(pitch, -90.0F, 90.0F), std::remainder(yaw, 360.0F)};
}

[[nodiscard]] inline float distanceSquared(Point a, Point b)
{
    const auto x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
    return x * x + y * y + z * z;
}

[[nodiscard]] inline bool wearPoseChanged(const WearPose &a, const WearPose &b)
{
    constexpr float position = 1.0F / 256.0F;
    constexpr float angle = 0.25F;
    return distanceSquared(a.origin, b.origin) >= position * position ||
           std::abs(a.pitch - b.pitch) >= angle || std::abs(std::remainder(a.yaw - b.yaw, 360.0F)) >= angle;
}

[[nodiscard]] constexpr bool otherWearClient(std::uint64_t viewer, std::uint64_t owner, bool same_connection)
{
    return viewer != owner && !same_connection;
}

// Network notifications only mark known players dirty. Inventory is read on the main thread.
class EquipmentChanges {
  public:
    using Ids = std::unordered_set<std::uint64_t>;

    void watch(std::uint64_t id)
    {
        mWatched.insert(id);
        mDirty.insert(id);
    }

    void forget(std::uint64_t id)
    {
        mWatched.erase(id);
        mDirty.erase(id);
    }

    void mark(std::uint64_t id)
    {
        if (mWatched.contains(id)) {
            mDirty.insert(id);
        }
    }

    [[nodiscard]] Ids take()
    {
        return std::exchange(mDirty, {});
    }

  private:
    Ids mWatched, mDirty;
};

class HelmetWear {
  public:
    template <typename Load> void update(std::optional<std::string> key, std::uint64_t &sequence, Load load)
    {
        if (key == mKey) {
            return;
        }
        reset();
        if (key) {
            mVisual = load(*key);
            mKey = std::move(key);
            if (mVisual) {
                mRevision = ++sequence;
            }
        }
    }

    void reset()
    {
        mKey.reset();
        mVisual.reset();
        mRevision = 0;
    }

    [[nodiscard]] const std::shared_ptr<const std::string> &visual() const noexcept
    {
        return mVisual;
    }
    [[nodiscard]] std::uint64_t revision() const noexcept
    {
        return mRevision;
    }

  private:
    std::optional<std::string> mKey;
    std::shared_ptr<const std::string> mVisual;
    std::uint64_t mRevision = 0;
};

struct WearTarget {
    std::uint64_t revision;
    WearPose pose;
    std::shared_ptr<const std::string> skin;
};

// The completed active list owns the skin and pose until all recipients have been served.
// Keep the first eight eligible owners, ordered by runtime ID as in the old map.
class WearTargets {
  public:
    using Entry = std::pair<std::uint64_t, const WearTarget *>;
    static constexpr std::size_t kCapacity = 8;

    void add(std::uint64_t, const WearTarget &&) = delete;
    void add(std::uint64_t id, const WearTarget &target) noexcept
    {
        if (full()) {
            return;
        }
        const auto end = mEntries.begin() + mSize;
        const auto it = std::ranges::lower_bound(mEntries.begin(), end, id, {}, &Entry::first);
        if (it == end || it->first != id) {
            std::move_backward(it, end, end + 1);
            *it = {id, &target};
            ++mSize;
        }
    }
    [[nodiscard]] bool full() const noexcept
    {
        return mSize == kCapacity;
    }
    [[nodiscard]] std::span<const Entry> entries() const noexcept
    {
        return {mEntries.data(), mSize};
    }
    [[nodiscard]] const WearTarget *find(std::uint64_t id) const noexcept
    {
        const auto list = entries();
        const auto it = std::ranges::lower_bound(list, id, {}, &Entry::first);
        return it != list.end() && it->first == id ? it->second : nullptr;
    }

  private:
    std::array<Entry, kCapacity> mEntries{};
    std::size_t mSize = 0;
};

struct WearActor {
    ActorUuid uuid;
    ActorId id;
};

class WearView {
  public:
    template <typename Spawn, typename Move, typename Reveal, typename Animate, typename Remove>
    void refresh(std::uint64_t viewer, const WearTargets &targets, ActorId &next, std::uint64_t tick,
                 Spawn spawn, Move move, Reveal reveal, Animate animate, Remove remove)
    {
        for (auto it = mShown.begin(); it != mShown.end();) {
            auto &entry = it->second;
            const auto found = targets.find(it->first);
            if (it->first == viewer || !found || found->revision != entry.revision ||
                distanceSquared(found->pose.origin, entry.sent.origin) > 64.0F) {
                remove(entry.actor);
                it = mShown.erase(it);
                continue;
            }
            const auto &pose = found->pose;
            if (wearPoseChanged(entry.sent, pose)) {
                move(entry.actor.id, pose);
                entry.sent = pose;
            }
            if (!entry.revealed && tick >= entry.born + 20) {
                reveal(entry.actor.id);
                entry.revealed = true;
            }
            if (!entry.animated && tick >= entry.born + 30) {
                animate(entry.actor.id);
                entry.animated = true;
            }
            ++it;
        }
        for (const auto &[owner, target] : targets.entries()) {
            if (owner == viewer || mShown.contains(owner)) {
                continue;
            }
            const auto actor = spawn(next++, *target);
            mShown.emplace(owner, Entry{actor, target->revision, tick, target->pose});
            break;  // Spread large PlayerList skin loads across ticks per observer.
        }
    }

    template <typename Remove> void clear(Remove remove)
    {
        for (const auto &[owner, entry] : mShown) {
            remove(entry.actor);
        }
        mShown.clear();
    }

  private:
    struct Entry {
        WearActor actor;
        std::uint64_t revision, born;
        WearPose sent;
        bool revealed = false;
        bool animated = false;
    };
    std::map<std::uint64_t, Entry> mShown;
};

}  // namespace enderskull
