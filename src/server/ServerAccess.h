#pragma once

#include "commands/Messages.h"
#include "protocol/Packets.h"
#include "world/Head.h"

#include <endstone/command/command_sender.h>
#include <endstone/inventory/item_stack.h>
#include <optional>
#include <string>

namespace endstone {
class Player;
class Server;
}  // namespace endstone

namespace enderskull {

namespace msg = messages;

inline constexpr char kAvatarPermission[] = "enderskull.avatar";
inline constexpr auto kHeadItem = endstone::ItemTypeId::minecraft("player_head");
inline const std::string kSkinTag = "EnderSkull";

[[nodiscard]] std::optional<std::string> skullSkinKey(const std::optional<endstone::ItemStack> &item);
[[nodiscard]] ActorUuid avatarPlayerId(const endstone::Player &player);
[[nodiscard]] msg::Language serverLanguage(const endstone::Server &server);
void send(const endstone::Player &viewer, const protocol::Packet &packet);
void sendUsage(const endstone::CommandSender &sender);

template <typename Phrase, typename... Args>
void reply(const endstone::CommandSender &sender, const Phrase &phrase, const Args &...args)
{
    sender.sendMessage(std::string(phrase.get(serverLanguage(sender.getServer()), args...)));
}

template <typename Phrase, typename... Args>
void replyError(const endstone::CommandSender &sender, const Phrase &phrase, const Args &...args)
{
    sender.sendErrorMessage(std::string(phrase.get(serverLanguage(sender.getServer()), args...)));
}

}  // namespace enderskull
