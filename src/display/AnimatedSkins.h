#pragma once

#include "protocol/Packets.h"

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace enderskull {

class Store;

[[nodiscard]] std::optional<std::string> loadAnimatedSkin(const Store &store, std::string_view key);

// One refresh round. Wearers can retain ownership of a verified wire snapshot after the round ends.
class AnimatedSkins {
  public:
    using Visual = std::shared_ptr<const std::string>;
    using Load = std::function<std::optional<std::string>(std::string_view)>;

    explicit AnimatedSkins(const Store &store);
    explicit AnimatedSkins(Load load, std::size_t maxEntries = 128, std::size_t maxBytes = 16 * 1024 * 1024);

    [[nodiscard]] Visual get(std::string_view key, std::string_view storedPersona = {});

    protocol::SpawnBatch spawns;

  private:
    Load mLoad;
    std::optional<std::map<std::string, Visual, std::less<>>> mEntries;
    const std::size_t mMaxEntries, mMaxBytes;
    std::size_t mBytes = 0;
};

}  // namespace enderskull
