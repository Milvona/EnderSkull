#pragma once

#include "appearance.h"
#include "packets.h"
#include "store.h"

namespace enderskull {

[[nodiscard]] inline std::optional<std::string> loadAnimatedSkin(const Store &store, std::string_view key)
{
    if (isPersonaKey(key)) {
        return store.loadAnimatedPersona(key);
    }
    if (!isClassicSkinKey(key)) {
        return std::nullopt;
    }
    const auto skin = store.loadClassicSkin(key);
    return skin ? protocol::serializeClassicSkin(key, skin->rgba, protocol::kSkinEngineVersion, skin->slim)
                : std::nullopt;
}

}  // namespace enderskull
