#pragma once

#include "display/Wear.h"
#include "world/Head.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace enderskull::frame {

// A per-recipient spatial index, never a cache of block validity, frame items or map nodes.
class Selection {
  public:
    static constexpr std::size_t kMaxFrames = 128, kMaxVisible = 16;

    [[nodiscard]] static float distance(Point here, BlockPos pos) noexcept
    {
        return distanceSquared(here, {static_cast<float>(pos.x) + 0.5F, static_cast<float>(pos.y) + 0.5F,
                                      static_cast<float>(pos.z) + 0.5F});
    }

    void invalidate() noexcept
    {
        ++mRevision;
        mValid = false;
    }
    void wake() noexcept
    {
        mSettled = false;
    }
    void settle() noexcept
    {
        mSettled = true;
    }
    [[nodiscard]] bool needsVisit(std::uint64_t tick) const noexcept
    {
        return mCount && (!mSettled || tick % 5 == 0);
    }
    [[nodiscard]] std::span<const BlockPos> positions() const noexcept
    {
        return {mPositions.data(), mCount};
    }

    // Return the number of distances evaluated. A full scan emits eligible positions and retry deadlines.
    template <typename Scan, typename Leave>
    std::size_t update(Point here, std::uint64_t tick, const Scan &scan, const Leave &leave)
    {
        const bool current = mValid && tick < mNextRetry;
        if (current && here.x == mFeet.x && here.y == mFeet.y && here.z == mFeet.z) {
            return 0;
        }
        const bool local = current && distanceSquared(here, mAnchor) <= kStride * kStride;
        const auto revision = mRevision;
        mValid = false;  // An interrupted rebuild must not make a stale shortlist reusable.
        std::array<Candidate, kMaxFrames> candidates;
        std::size_t count = 0, visible = 0, scanned = 0;
        const auto collect = [&](BlockPos pos) {
            if (++scanned > kMaxFrames) {
                throw std::length_error("Too many tracked item frames");
            }
            const auto d = distance(here, pos);
            if (d <= kOuter * kOuter) {
                candidates[count++] = {pos, d};
                visible += d <= kRadius * kRadius;
            }
        };
        if (local) {
            for (const auto pos : mShortlist) {
                collect(pos);
            }
        }
        else {
            mNextRetry = std::numeric_limits<std::uint64_t>::max();
            scan([&](BlockPos pos, std::uint64_t retryAt) {
                if (retryAt <= tick) {
                    collect(pos);
                }
                else {
                    mNextRetry = std::min(mNextRetry, retryAt);
                }
            });
            mAnchor = here;
            wake();
        }

        visible = std::min(visible, kMaxVisible);
        const std::span ranked(candidates.data(), count);
        if (visible) {
            std::ranges::partial_sort(ranked, ranked.begin() + visible, {}, [](const Candidate &item) {
                return std::pair{item.distance, item.pos};
            });
        }
        if (!local) {
            // Over one stride the 16th frame can recede by one stride and a challenger can
            // approach by one. Round out the bound, but keep the actual rank and radius exact.
            const float cutoff = visible < kMaxVisible
                                     ? kOuter
                                     : std::sqrt(ranked[visible - 1].distance) + 2 * kStride + kGuard;
            mShortlist.clear();
            for (const auto &candidate : ranked) {
                if (candidate.distance <= cutoff * cutoff) {
                    mShortlist.push_back(candidate.pos);
                }
            }
        }
        const auto selected = ranked.first(visible);
        if (visible != mCount) {
            wake();
        }
        for (const auto pos : positions()) {
            if (std::ranges::find(selected, pos, &Candidate::pos) == selected.end()) {
                wake();
                leave(pos);
            }
        }
        mCount = visible;
        for (std::size_t i = 0; i < visible; ++i) {
            mPositions[i] = selected[i].pos;
        }
        mFeet = here;
        mValid = revision == mRevision;  // A retirement send can synchronously invalidate the index.
        return scanned;
    }

  private:
    static constexpr float kRadius = 32.0F, kStride = 1.0F, kGuard = 0.001F;
    static constexpr float kOuter = kRadius + kStride + kGuard;
    struct Candidate {
        BlockPos pos;
        float distance;
    };

    std::array<BlockPos, kMaxVisible> mPositions{};
    std::vector<BlockPos> mShortlist;
    std::size_t mCount = 0;
    Point mFeet{}, mAnchor{};
    std::uint64_t mNextRetry = 0, mRevision = 0;
    bool mValid = false, mSettled = false;
};

}  // namespace enderskull::frame
