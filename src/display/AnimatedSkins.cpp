#include "display/AnimatedSkins.h"

#include "appearance/Appearance.h"
#include "protocol/Packets.h"
#include "storage/Store.h"
#include "world/Head.h"

#include <utility>

namespace enderskull {

std::optional<std::string> loadAnimatedSkin(const Store &store, std::string_view key)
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

AnimatedSkins::AnimatedSkins(const Store &store)
    : AnimatedSkins([&store](std::string_view key) { return loadAnimatedSkin(store, key); })
{
}

AnimatedSkins::AnimatedSkins(Load load, std::size_t maxEntries, std::size_t maxBytes)
    : mLoad(std::move(load)), mMaxEntries(maxEntries), mMaxBytes(maxBytes)
{
}

AnimatedSkins::Visual AnimatedSkins::get(std::string_view key, std::string_view storedPersona)
{
    if (key.empty() || key.size() > 128) {
        return {};
    }
    if (mEntries) {
        if (const auto entry = mEntries->find(key); entry != mEntries->end()) {
            return entry->second;
        }
    }
    auto decoded = storedPersona.empty() ? mLoad(key) : prepareAnimatedPersona(key, storedPersona);
    auto visual = decoded ? std::make_shared<const std::string>(std::move(*decoded)) : Visual{};
    const auto size = visual ? visual->size() : 0;
    if ((!mEntries ? 0 : mEntries->size()) < mMaxEntries && size <= mMaxBytes - mBytes) {
        if (!mEntries) {
            mEntries.emplace();
        }
        mEntries->emplace(key, visual);
        mBytes += size;
    }
    return visual;
}

}  // namespace enderskull
