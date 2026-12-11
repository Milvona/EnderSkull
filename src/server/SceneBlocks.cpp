#include "server/SceneBlocks.h"

#include "world/ChunkCache.h"

#include <endstone/level/dimension.h>
#include <endstone/level/level.h>

namespace enderskull {
namespace {

BlockSnapshot readBlock(const endstone::Dimension &dimension, BlockPos pos)
{
    const auto block = dimension.getBlockAt(pos.x, pos.y, pos.z);
    if (!block) {
        return {};
    }
    const auto type = block->getType();
    if (type == kHeadBlock) {
        return {BlockKind::Head};
    }
    const bool glow = type == "minecraft:glow_frame";
    if (!glow && type != "minecraft:frame") {
        return {BlockKind::Other};
    }
    BlockSnapshot result{glow ? BlockKind::GlowFrame : BlockKind::Frame};
    if (const auto data = block->getData()) {
        const auto states = data->getBlockStates();
        for (const auto *name : {"facing_direction", "minecraft:facing_direction"}) {
            if (const auto it = states.find(name); it != states.end()) {
                if (const auto *value = std::get_if<int>(&it->second); value && *value >= 0 && *value < 6) {
                    result.face = *value;
                    break;
                }
            }
        }
    }
    return result;
}

}  // namespace

std::string dimensionKey(const endstone::Dimension &dimension)
{
    return dimension.getLevel().getName() + ':' + dimension.getName();
}

bool SceneBlocks::loaded(std::string_view dimension, ChunkPos chunk) const
{
    return mChunks.contains(dimension, chunk);
}

BlockSnapshot SceneBlocks::read(const endstone::Dimension &dimension, std::string_view key, BlockPos pos)
{
    if (!loaded(key, chunkPosition(pos))) {
        return {};
    }
    return mRound.read(key, pos, [&](BlockPos at) { return readBlock(dimension, at); });
}

}  // namespace enderskull
