#include "commands/Messages.h"
#include "server/Plugin.h"
#include "server/ServerAccess.h"
#include "world/Head.h"

#include <utility>

namespace enderskull {

namespace {

msg::Text javaErrorText(JavaError error)
{
    switch (error) {
    case JavaError::UnknownPlayer:
        return msg::kJavaPlayerNotFound;
    case JavaError::NoSkin:
        return msg::kJavaNoSkin;
    case JavaError::MissingTexture:
        return msg::kJavaTextureNotFound;
    case JavaError::InvalidTexture:
        return msg::kJavaInvalidTexture;
    case JavaError::Unavailable:
        return msg::kMojangUnavailable;
    }
    return msg::kJavaLookupFailed;
}

msg::Text bedrockErrorText(BedrockError error)
{
    switch (error) {
    case BedrockError::InvalidGamertag:
        return msg::kInvalidGamertag;
    case BedrockError::UnknownGamertag:
        return msg::kUnknownGamertag;
    case BedrockError::NoModel:
        return msg::kNoModel;
    case BedrockError::UnsupportedModel:
        return msg::kUnsupportedModel;
    case BedrockError::ResolverUnavailable:
        return msg::kXboxUnavailable;
    case BedrockError::ModelUnavailable:
        return msg::kModelUnavailable;
    }
    return msg::kBedrockLookupFailed;
}

}  // namespace

bool EnderSkullPlugin::onCommand(endstone::CommandSender &sender, const endstone::Command &,
                                 const std::vector<std::string> &args)
{
    const auto mode = args.empty() ? std::string_view{} : std::string_view(args.front());
    if (mode == "help") {
        sendUsage(sender);
        return true;
    }
    auto *player = sender.asPlayer();
    if (!player) {
        replyError(sender, msg::kInGameOnly);
        return true;
    }
    if (!mStore || !protocol::supports(player->getGameVersion())) {
        replyError(sender, msg::kUnsupportedClient, protocol::kGameVersion);
        return true;
    }

    try {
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

void EnderSkullPlugin::deliverBedrock()
{
    if (!mBedrock) {
        return;
    }
    const auto completed = mBedrock->takeCompleted();
    if (completed.empty()) {
        return;
    }
    for (auto *player : getServer().getOnlinePlayers()) {
        const auto viewer = mViewers.find(player->getUniqueId());
        if (viewer == mViewers.end() || !viewer->second.bedrock_request) {
            continue;
        }
        auto &request = viewer->second.bedrock_request;
        const auto result = std::ranges::find(completed, request->key, &BedrockWorker::Completion::key);
        if (result == completed.end()) {
            continue;
        }
        auto name = std::move(request->display_name);
        request.reset();
        try {
            if (const auto *model = std::get_if<HeadModel>(&result->result)) {
                if (const auto id = mStore->saveModel(*model)) {
                    giveHeadItem(*player, *id, msg::kPlayerHead.get(serverLanguage(getServer()), name));
                }
                else {
                    replyError(*player, msg::kModelSaveFailed);
                }
            }
            else {
                replyError(*player, bedrockErrorText(std::get<BedrockError>(result->result)));
            }
        }
        catch (const std::exception &error) {
            reportCreateError(*player, error);
        }
    }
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

void EnderSkullPlugin::deliverJava()
{
    if (!mJava) {
        return;
    }
    const auto completed = mJava->takeCompleted();
    if (completed.empty()) {
        return;
    }
    for (auto *player : getServer().getOnlinePlayers()) {
        const auto it = mViewers.find(player->getUniqueId());
        if (it == mViewers.end() || !it->second.java_request) {
            continue;
        }
        const auto result = std::ranges::find(completed, *it->second.java_request, &JavaCompletion::key);
        if (result == completed.end()) {
            continue;
        }
        it->second.java_request.reset();
        try {
            if (const auto *skin = std::get_if<JavaSkin>(&result->result)) {
                const auto language = serverLanguage(getServer());
                const auto title = skin->player_name.empty()
                                       ? std::string(msg::kJavaTextureHead.get(language))
                                       : msg::kPlayerHead.get(language, skin->player_name);
                giveHead(*player, skin->texture, title);
            }
            else {
                replyError(*player, javaErrorText(std::get<JavaError>(result->result)));
            }
        }
        catch (const std::exception &error) {
            reportCreateError(*player, error);
        }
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
