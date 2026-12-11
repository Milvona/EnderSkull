#pragma once

#include "world/Head.h"

#include <map>
#include <utility>
#include <vector>

namespace enderskull {

using ChunkHeads = std::vector<std::pair<BlockPos, Head>>;
using NearbyHeads = std::map<BlockPos, Head>;

// The caller owns the dimension and head until writeHeads returns. Null head means erase.
struct HeadWrite {
    std::string_view dimension;
    BlockPos position;
    const Head *head;
};

}  // namespace enderskull
