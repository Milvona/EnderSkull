#include "commands/Arguments.h"
#include "commands/LookupBatch.h"
#include "commands/Messages.h"
#include "protocol/Packets.h"
#include "server/Plugin.h"
#include "server/ServerAccess.h"
#include "world/Head.h"

#include <utility>

namespace enderskull {

bool EnderSkullPlugin::onCommand(endstone::CommandSender &sender, const endstone::Command &,
                                 const std::vector<std::string> &params)
{
    const auto mode = params.empty() ? std::string_view{} : std::string_view(params.front());
    if (mode == "help") {
        sendUsage(sender);
        return true;
    }
    auto *player = sender.asPlayer();
    if (!player) {
        replyError(sender, msg::kInGameOnly);
        return true;
    }
    if (!mStore) {
        replyError(sender, msg::kWorldRequired, protocol::kVersion);
        return true;
    }

    try {
        auto args = params;
        if (params.size() == 2) {
            args.pop_back();
            if (!splitArguments(params.back(), args)) {
                sendUsage(sender);
                return true;
            }
        }
        if (mode == "avatar") {
            handleAvatar(*player, args);
            return true;
        }
        if (mode == "java" || mode == "texture") {
            if (args.size() != 2) {
                sendUsage(sender);
            }
            else {
                requestJava(*player, mode == "java" ? JavaSource::Player : JavaSource::Texture, args[1]);
            }
            return true;
        }

        const std::size_t index = mode == "bedrock" ? 1 : 0;
        if (args.size() > index + 1) {
            sendUsage(sender);
            return true;
        }
        const auto *source = args.size() == index ? player : getServer().getPlayer(args[index]);
        if (source) {
            giveBedrockHead(*player, *source);
        }
        else if (mode == "bedrock") {
            requestBedrock(*player, args[index]);
        }
        else {
            replyError(sender, msg::kNoOnlinePlayer);
        }
    }
    catch (const std::exception &error) {
        reportCreateError(sender, error);
    }
    return true;
}

void EnderSkullPlugin::reportCreateError(endstone::CommandSender &sender, const std::exception &error)
{
    getLogger().error(msg::kLogCreateFailed.get(serverLanguage(getServer()), error.what()));
    replyError(sender, msg::kCreateFailed);
}

void EnderSkullPlugin::requestBedrock(endstone::Player &player, const std::string &name)
{
    if (!mOfflineBedrock) {
        replyError(player, msg::kOfflineDisabled);
        return;
    }
    auto key = bedrockGamertag(name);
    if (!key) {
        replyError(player, msg::kInvalidGamertag);
        return;
    }
    const auto it = mViewers.find(player.getUniqueId());
    if (it == mViewers.end()) {
        replyError(player, msg::kClientNotReady);
        return;
    }
    if (it->second.bedrock_request) {
        reply(player, msg::kBedrockPending);
        return;
    }
    if (!mBedrock) {
        mBedrock.emplace();
    }
    if (!mBedrock->submit(*key)) {
        replyError(player, msg::kBedrockBusy);
        return;
    }
    it->second.bedrock_request = BedrockRequest{std::move(*key), name};
    reply(player, msg::kBedrockSearching);
}

void EnderSkullPlugin::requestJava(endstone::Player &player, JavaSource source, std::string_view value)
{
    auto key = makeJavaKey(source, value);
    if (!key) {
        replyError(player, source == JavaSource::Player ? msg::kBadJavaName : msg::kBadTextureInput);
        return;
    }
    const auto it = mViewers.find(player.getUniqueId());
    if (it == mViewers.end()) {
        replyError(player, msg::kClientNotReady);
        return;
    }
    if (it->second.java_request) {
        reply(player, msg::kJavaPending);
        return;
    }
    if (!mJava) {
        mJava.emplace();
    }
    if (!mJava->submit(*key)) {
        replyError(player, msg::kJavaBusy);
        return;
    }
    it->second.java_request = std::move(*key);
    reply(player, msg::kJavaSearching);
}

void EnderSkullPlugin::deliverLookups(std::span<endstone::Player *const> players)
{
    LookupBatch<JavaWorker> java(mJava);
    LookupBatch<BedrockWorker> bedrock(mBedrock);
    if (java.empty() && bedrock.empty()) {
        return;
    }
    const PrepareHead prepare{*mStore, serverLanguage(getServer())};
    for (auto *player : players) {
        const auto id = player->getUniqueId();
        const auto deliver = [&](auto &batch, auto member) {
            if (batch.empty()) {
                return;
            }
            const auto viewer = mViewers.find(id);
            if (viewer == mViewers.end()) {
                return;
            }
            try {
                batch.deliver(viewer->second.*member, prepare,
                              [&](const auto &request, const LookupOutcome &outcome) {
                                  if (const auto *error = std::get_if<msg::Text>(&outcome)) {
                                      replyError(*player, *error);
                                      return;
                                  }
                                  const auto &head = std::get<LookupHead>(outcome);
                                  giveHeadItem(*player, head.key, prepare.title(head, request));
                              });
            }
            catch (const std::exception &error) {
                reportCreateError(*player, error);
            }
        };
        deliver(java, &Viewer::java_request);
        deliver(bedrock, &Viewer::bedrock_request);
    }
}

void EnderSkullPlugin::giveBedrockHead(endstone::Player &player, const endstone::Player &source)
{
    const auto skin = source.getSkin();
    const auto &image = skin.getImage();
    const auto slim =
        mClassicArms.slim(avatarPlayerId(source), image.getData(), image.getWidth(), image.getHeight())
            .value_or(false);
    const auto texture =
        captureTexture(image.getData(), image.getWidth(), image.getHeight(), image.getDepth(), slim);
    if (texture) {
        giveHead(player, *texture, msg::kPlayerHead.get(serverLanguage(getServer()), source.getName()));
    }
    else {
        replyError(player, msg::kUnsupportedBedrockSkin);
    }
}

void EnderSkullPlugin::giveHead(endstone::Player &player, const Texture &texture, std::string_view title)
{
    mStore->saveSkin(texture);
    giveHeadItem(player, texture.key, title);
}

void EnderSkullPlugin::givePersonaHead(endstone::Player &player, const AvatarAppearance &appearance)
{
    if (!appearance.persona) {
        replyError(player, msg::kNotPersona);
        return;
    }
    const auto key = mStore->savePersona(appearance);
    if (!key) {
        replyError(player, msg::kPersonaSaveFailed);
        return;
    }
    giveHeadItem(player, *key, msg::kPersonaHead.get(serverLanguage(getServer())));
}

void EnderSkullPlugin::giveHeadItem(endstone::Player &player, const std::string &key, std::string_view title)
{
    endstone::ItemStack item(kHeadItem);
    if (auto meta = item.getItemMeta()) {
        meta->setDisplayName(std::string(title));
        item.setItemMeta(meta.get());
    }
    auto tag = item.getNbt();
    tag.insert_or_assign(kSkinTag, endstone::StringTag(key));
    item.setNbt(tag);
    if (player.getInventory().addItem(std::move(item)).empty()) {
        reply(player, msg::kIssued, title);
    }
    else {
        replyError(player, msg::kInventoryFull);
    }
}

}  // namespace enderskull
