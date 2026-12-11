#pragma once

#include "world/BlockRound.h"
#include "world/HeadRows.h"

#include <map>
#include <span>
#include <utility>
#include <vector>

namespace enderskull {

class PendingHeads {
  public:
    void set(std::string dimension, BlockPos pos, bool expectHead, std::optional<Head> head = {})
    {
        mChanges.insert_or_assign({std::move(dimension), chunkPosition(pos), pos},
                                  Change{expectHead, std::move(head)});
    }

    [[nodiscard]] bool empty() const noexcept
    {
        return mChanges.empty();
    }
    void clear() noexcept
    {
        mChanges.clear();
    }

    template <typename Read, typename Write, typename Invalidate>
    void flush(const Read &inspect, const Write &write, const Invalidate &invalidate)
    {
        auto batch = std::exchange(mChanges, {});
        try {
            std::vector<HeadWrite> confirmed;
            confirmed.reserve(batch.size());
            for (const auto &[key, change] : batch) {
                const auto kind = inspect(key.dimension, key.pos);
                if (kind != BlockKind::Unloaded && (kind == BlockKind::Head) == change.expectHead) {
                    confirmed.push_back({key.dimension, key.pos, change.head ? &*change.head : nullptr});
                }
            }
            if (!mChanges.empty()) {
                // Reentrant world changes take precedence over the just-read native observations.
                mChanges.merge(batch);
                return;
            }
            if (confirmed.empty()) {
                return;
            }
            write(std::span<const HeadWrite>(confirmed));
            std::optional<std::pair<std::string_view, ChunkPos>> previous;
            for (const auto &change : confirmed) {
                const auto group = std::pair{change.dimension, chunkPosition(change.position)};
                if (previous != group) {
                    invalidate(group.first, group.second);
                    previous = group;
                }
            }
        }
        catch (...) {
            mChanges.merge(batch);
            throw;
        }
    }

  private:
    struct Key {
        std::string dimension;
        ChunkPos chunk;
        BlockPos pos;

        auto operator<=>(const Key &) const = default;
    };

    struct Change {
        bool expectHead;
        std::optional<Head> head;
    };

    std::map<Key, Change> mChanges;
};

}  // namespace enderskull
