#pragma once

#include "world/BlockRound.h"

namespace endstone {
class Dimension;
}

namespace enderskull {

class ChunkCache;
inline constexpr std::string_view kHeadBlock = "minecraft:player_head";

[[nodiscard]] std::string dimensionKey(const endstone::Dimension &dimension);

// Public Endstone reads only; no Block, BlockData or NBT view is stored beyond the read.
class SceneBlocks {
  public:
    explicit SceneBlocks(const ChunkCache &chunks) : mChunks(chunks)
    {
    }

    [[nodiscard]] BlockRound::Scope beginRound(bool share) noexcept
    {
        return mRound.begin(share);
    }
    [[nodiscard]] bool loaded(std::string_view dimension, ChunkPos chunk) const;
    [[nodiscard]] BlockSnapshot read(const endstone::Dimension &dimension, std::string_view key,
                                     BlockPos pos);
    void invalidate(std::string_view dimension, BlockPos pos) noexcept
    {
        mRound.invalidate(dimension, pos);
    }
    void invalidateAll() noexcept
    {
        mRound.invalidateAll();
    }
    void clear() noexcept
    {
        mRound.clear();
    }

  private:
    const ChunkCache &mChunks;
    BlockRound mRound;
};

}  // namespace enderskull
