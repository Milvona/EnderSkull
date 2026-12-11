#pragma once

#include "world/HeadRows.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>

namespace enderskull {

class ChunkCache {
  public:
    void load(const std::string &dimension, ChunkPos chunk)
    {
        mDimensions[dimension].try_emplace(chunk);
    }

    void unload(std::string_view dimension, ChunkPos chunk)
    {
        if (const auto it = mDimensions.find(dimension); it != mDimensions.end()) {
            it->second.erase(chunk);
            if (it->second.empty()) {
                mDimensions.erase(it);
            }
        }
    }

    void invalidate(std::string_view dimension, ChunkPos chunk) noexcept
    {
        if (const auto dim = mDimensions.find(dimension); dim != mDimensions.end()) {
            if (const auto it = dim->second.find(chunk); it != dim->second.end()) {
                it->second.reset();
            }
        }
    }

    [[nodiscard]] bool contains(std::string_view dimension, ChunkPos chunk) const
    {
        const auto dim = mDimensions.find(dimension);
        return dim != mDimensions.end() && dim->second.contains(chunk);
    }

    void clear()
    {
        mDimensions.clear();
    }

    template <typename Read, typename Visible>
    NearbyHeads nearby(std::string_view dimension, Point center, int radius, std::size_t limit, Read read,
                       Visible visible)
    {
        const auto dim = mDimensions.find(dimension);
        if (dim == mDimensions.end() || limit == 0) {
            return {};
        }

        // Both callbacks are read-only with respect to this cache; row borrows stay within this call.
        struct Candidate {
            double distance;
            BlockPos pos;
            const Head *head;
        };
        std::vector<Candidate> candidates;
        const auto to_chunk = [](double block) { return static_cast<int>(std::floor(block / 16.0)); };
        const auto max_x = to_chunk(static_cast<double>(center.x) + radius);
        const auto max_z = to_chunk(static_cast<double>(center.z) + radius);
        for (int x = to_chunk(static_cast<double>(center.x) - radius); x <= max_x; ++x) {
            for (int z = to_chunk(static_cast<double>(center.z) - radius); z <= max_z; ++z) {
                const ChunkPos chunk{x, z};
                const auto it = dim->second.find(chunk);
                if (it == dim->second.end()) {
                    continue;
                }
                if (!it->second) {
                    it->second = read(chunk);
                }
                for (const auto &[pos, head] : *it->second) {
                    const double dx = static_cast<double>(pos.x) - center.x;
                    const double dy = static_cast<double>(pos.y) - center.y;
                    const double dz = static_cast<double>(pos.z) - center.z;
                    const auto distance = dx * dx + dy * dy + dz * dz;
                    if (distance <= static_cast<double>(radius) * radius) {
                        candidates.push_back({distance, pos, &head});
                    }
                }
            }
        }

        // Stale and unsupported heads must not consume a visible slot.
        const auto order = [](const Candidate &entry) { return std::pair(entry.distance, entry.pos); };
        std::ranges::make_heap(candidates, std::ranges::greater{}, order);
        NearbyHeads result;
        while (!candidates.empty() && result.size() < limit) {
            std::ranges::pop_heap(candidates, std::ranges::greater{}, order);
            const auto [distance, pos, head] = candidates.back();
            candidates.pop_back();
            if (visible(pos, *head)) {
                result.emplace(pos, *head);
            }
        }
        return result;
    }

  private:
    std::map<std::string, std::map<ChunkPos, std::optional<ChunkHeads>>, std::less<>> mDimensions;
};

}  // namespace enderskull
