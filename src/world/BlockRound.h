#pragma once

#include "world/Head.h"

#include <functional>
#include <iterator>
#include <map>
#include <unordered_map>
#include <utility>

namespace enderskull {

enum class BlockKind : std::uint8_t {
    Unloaded,
    Other,
    Head,
    Frame,
    GlowFrame
};

struct BlockSnapshot {
    BlockKind kind = BlockKind::Unloaded;
    int face = -1;

    [[nodiscard]] std::optional<int> frameFace(bool glow) const noexcept
    {
        return kind == (glow ? BlockKind::GlowFrame : BlockKind::Frame) && face >= 0 && face < 6
                   ? std::optional{face}
                   : std::nullopt;
    }
};

// Main-thread reads only: nodes may be reused, but no previous round's observation is returned.
class BlockRound {
  public:
    explicit BlockRound(std::size_t limit = 8192) : mLimit(limit)
    {
    }
    BlockRound(const BlockRound &) = delete;
    BlockRound &operator=(const BlockRound &) = delete;

    class Scope {
      public:
        Scope(const Scope &) = delete;
        Scope &operator=(const Scope &) = delete;
        ~Scope()
        {
            mCache.mActive = mNested;
        }

      private:
        friend class BlockRound;
        Scope(BlockRound &cache, bool share) noexcept : mCache(cache), mNested(cache.mActive)
        {
            if (share && !mNested) {
                cache.mActive = true;
                cache.invalidateAll();
            }
        }

        BlockRound &mCache;
        bool mNested;
    };

    [[nodiscard]] Scope begin(bool share = true) noexcept
    {
        return Scope(*this, share);
    }

    void invalidate(std::string_view dimension, BlockPos pos) noexcept
    {
        if (mActive) {
            ++mMutation;
            if (const auto dim = mEntries.find(dimension); dim != mEntries.end()) {
                mSize -= dim->second.erase(pos);
                if (dim->second.empty()) {
                    mEntries.erase(dim);
                }
            }
        }
    }

    void invalidateAll() noexcept
    {
        ++mMutation;
        if (++mRound == 0) {
            clear();
            mRound = 1;
            mPruned = 0;
        }
    }

    void clear() noexcept
    {
        ++mMutation;
        mEntries.clear();
        mSize = 0;
    }

    template <typename Read>
    [[nodiscard]] BlockSnapshot read(std::string_view dimension, BlockPos pos, const Read &probe)
    {
        if (!mActive || !mLimit) {
            return probe(pos);
        }
        if (auto *entry = find(dimension, pos); entry && entry->round == mRound) {
            return entry->snapshot;
        }
        const auto mutation = mMutation;
        const auto snapshot = probe(pos);
        if (mutation != mMutation) {
            return {};  // A reentrant invalidation made the in-flight observation uncertain.
        }
        if (auto *entry = find(dimension, pos)) {
            *entry = {mRound, snapshot};
        }
        else {
            prune();
            if (mSize < mLimit) {
                auto dim = mEntries.find(dimension);
                if (dim == mEntries.end()) {
                    dim = mEntries.try_emplace(std::string(dimension)).first;
                }
                mSize += dim->second.try_emplace(pos, mRound, snapshot).second;
            }
        }
        return snapshot;
    }

  private:
    struct PositionHash {
        std::size_t operator()(BlockPos pos) const noexcept
        {
            const auto mix = [](std::uint64_t bits) {
                bits = (bits ^ (bits >> 30)) * 0xbf58476d1ce4e5b9ULL;
                bits = (bits ^ (bits >> 27)) * 0x94d049bb133111ebULL;
                return bits ^ (bits >> 31);
            };
            const auto column = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.x)) << 32) |
                                static_cast<std::uint32_t>(pos.z);
            return static_cast<std::size_t>(mix(column) ^
                                            mix(static_cast<std::uint32_t>(pos.y) + 0x9e3779b97f4a7c15ULL));
        }
    };

    struct Entry {
        std::uint64_t round;
        BlockSnapshot snapshot;
    };

    [[nodiscard]] Entry *find(std::string_view dimension, BlockPos pos)
    {
        if (const auto dim = mEntries.find(dimension); dim != mEntries.end()) {
            if (const auto entry = dim->second.find(pos); entry != dim->second.end()) {
                return &entry->second;
            }
        }
        return nullptr;
    }

    void prune()
    {
        if (mSize < mLimit || mPruned == mRound) {
            return;
        }
        // Keep the hot nodes for reuse; never evict or grow past the limit to admit this round's misses.
        for (auto dim = mEntries.begin(); dim != mEntries.end();) {
            mSize -=
                std::erase_if(dim->second, [&](const auto &entry) { return entry.second.round != mRound; });
            dim = dim->second.empty() ? mEntries.erase(dim) : std::next(dim);
        }
        mPruned = mRound;
    }

    std::map<std::string, std::unordered_map<BlockPos, Entry, PositionHash>, std::less<>> mEntries;
    const std::size_t mLimit;
    std::size_t mSize = 0;
    std::uint64_t mRound = 0, mPruned = 0, mMutation = 0;
    bool mActive = false;
};

}  // namespace enderskull
