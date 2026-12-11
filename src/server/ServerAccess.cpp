#include "server/ServerAccess.h"

#include <algorithm>
#include <endstone/player.h>
#include <endstone/server.h>

namespace enderskull {

std::optional<std::string> skullSkinKey(const std::optional<endstone::ItemStack> &item)
{
    if (!item || item->getType().getId() != kHeadItem) {
        return std::nullopt;
    }
    const auto tag = item->getNbt();
    if (tag.contains(kSkinTag)) {
        if (const auto *skin = tag.at(kSkinTag).get_if<endstone::StringTag>()) {
            return skin->value();
        }
    }
    return std::nullopt;
}

ActorUuid avatarPlayerId(const endstone::Player &player)
{
    const auto id = player.getUniqueId();
    ActorUuid uuid{};
    std::ranges::copy(id, uuid.begin());
    return uuid;
}

void send(const endstone::Player &viewer, const protocol::Packet &packet)
{
    viewer.sendPacket(static_cast<int>(packet.id), packet.payload);
}

msg::Language serverLanguage(const endstone::Server &server)
{
    return msg::fromLocale(server.getLanguage().getLocale());
}

void sendUsage(const endstone::CommandSender &sender)
{
    const auto language = serverLanguage(sender.getServer());
    for (const auto &line : msg::kHelp) {
        sender.sendMessage(std::string(line.get(language)));
    }
    if (sender.hasPermission(kAvatarPermission)) {
        for (const auto &line : msg::kAvatarHelp) {
            sender.sendMessage(std::string(line.get(language)));
        }
    }
}

}  // namespace enderskull
