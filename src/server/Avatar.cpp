#include "commands/Messages.h"
#include "platform/Crypto.h"
#include "protocol/Packets.h"
#include "server/Plugin.h"
#include "server/SceneSafety.h"
#include "server/ServerAccess.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace enderskull {

namespace {

constexpr auto kAvatarWait = std::chrono::seconds(45);
constexpr auto kAvatarRejoinWait = std::chrono::seconds(60);
constexpr auto kAvatarLifetime = std::chrono::seconds(60);
constexpr auto kPackHandshakeLifetime = std::chrono::seconds(90);

}  // namespace

EnderSkullPlugin::AvatarAnchor EnderSkullPlugin::previewAnchor(const endstone::Player &viewer)
{
    const auto location = viewer.getLocation();
    const auto yaw = location.getYaw();
    const auto angle = yaw * (std::numbers::pi_v<float> / 180.0F);
    constexpr float distance = 3.0F;
    return {{location.getX() - std::sin(angle) * distance, location.getY(),
             location.getZ() + std::cos(angle) * distance},
            yaw + 180.0F};
}

void EnderSkullPlugin::handleAvatar(endstone::Player &viewer, const std::vector<std::string> &args)
{
    if (!viewer.hasPermission(kAvatarPermission)) {
        replyError(viewer, msg::kAvatarPermission);
        return;
    }
    const auto option = args.size() >= 2 ? std::string_view(args[1]) : std::string_view{};
    const bool explicit_ids = option == "original" || option == "named";
    const bool explicit_form = option == "head" || option == "full";
    const bool give = option == "give";
    const bool wants_rejoin = option == "rejoin";
    const bool clear = option == "clear";
    const std::size_t source_index = explicit_ids || explicit_form || give ? 2 : 1;
    const bool self = args.size() == source_index;
    const bool rejoin = wants_rejoin || ((explicit_form || give) && self);
    const auto ids = option == "original" ? AvatarSkinIds::Original : AvatarSkinIds::Preview;
    const auto form = option == "head" || give ? AvatarForm::Head : AvatarForm::Full;
    if (args.size() > source_index + 1 || ((wants_rejoin || clear) && args.size() != 2)) {
        sendUsage(viewer);
        return;
    }
    const auto it = mViewers.find(viewer.getUniqueId());
    if (it == mViewers.end() || it->second.ready_frame > mFrame) {
        replyError(viewer, msg::kClientNotReady);
        return;
    }
    auto &state = it->second;
    if (clear) {
        clearAvatar(viewer, state);
        reply(viewer, msg::kAvatarCleared);
        return;
    }

    if (form == AvatarForm::Head && !state.head_mask && !give) {
        replyError(viewer, msg::kHeadMaskRequired);
        return;
    }
    if (give && self && state.avatar) {
        givePersonaHead(viewer, *state.avatar->appearance);
        return;
    }
    if ((explicit_ids || explicit_form) && self && state.avatar) {
        const auto previous = *state.avatar;
        showAvatar(viewer, state, previous.appearance, explicit_ids ? ids : previous.ids,
                   explicit_form ? form : previous.form, previous.anchor);
        return;
    }

    const auto *source = rejoin || self ? &viewer : getServer().getPlayer(args[source_index]);
    if (!source) {
        replyError(viewer, msg::kNoOnlinePlayer);
        return;
    }
    if (!mAvatarCapture.arm(avatarPlayerId(viewer), avatarPlayerId(*source))) {
        replyError(viewer, msg::kAvatarBusy);
        return;
    }
    state.avatar_request.emplace(Clock::now() + (rejoin ? kAvatarRejoinWait : kAvatarWait), ids, form, rejoin,
                                 give);
    removeAvatar(viewer, state);
    if (rejoin) {
        reply(viewer, msg::kAvatarRejoin, kAvatarRejoinWait.count());
    }
    else {
        reply(viewer, msg::kAvatarWaiting, source->getName(), kAvatarWait.count());
    }
}

void EnderSkullPlugin::onAvatarPacket(endstone::PacketSendEvent &event)
{
    const auto id = static_cast<protocol::PacketId>(event.getPacketId());
    if (event.getSubClientId() == 0 &&
        (id == protocol::PacketId::MobArmorEquipment || id == protocol::PacketId::AddPlayer ||
         id == protocol::PacketId::RemoveActor || id == protocol::PacketId::ChangeDimension)) {
        mWearAudience.observe(id, event.getAddress(), event.getPayload());
    }
    if (id == protocol::PacketId::PlayerList || id == protocol::PacketId::PlayerSkin) {
        observeAppearancePacket(id, event.getPayload(), mClassicArms, mAvatarCapture);
    }
    else if (id == protocol::PacketId::ResourcePackStack && event.getSubClientId() == 0) {
        const auto address = event.getAddress();
        if (address.getHostname().empty() || address.getPort() == 0) {
            return;
        }
        const auto now = Clock::now();
        std::erase_if(mHeadMaskConnections, [&](const auto &entry) { return entry.second <= now; });
        mHeadMaskConnections.erase(address);
        if (mHeadMaskConnections.size() < 256 && protocol::requiresHeadMaskPack(event.getPayload())) {
            mHeadMaskConnections.emplace(address, now + kPackHandshakeLifetime);
        }
    }
}

bool EnderSkullPlugin::takeHeadMask(const endstone::Player &player)
{
    auto connection = mHeadMaskConnections.extract(player.getAddress());
    return !connection.empty() && connection.mapped() > Clock::now();
}

void EnderSkullPlugin::removeAvatar(const endstone::Player &viewer, Viewer &state)
{
    if (!state.avatar) {
        return;
    }
    const auto old = *state.avatar;
    state.avatar.reset();
    Cleanup cleanup;
    for (const auto &packet : protocol::despawnAvatar(old.uuid, old.actor)) {
        cleanup.attempt([&] { send(viewer, packet); });
    }
    cleanup.rethrow();
}

void EnderSkullPlugin::clearAvatar(const endstone::Player &viewer, Viewer &state)
{
    if (state.avatar_request) {
        mAvatarCapture.cancel(avatarPlayerId(viewer));
        state.avatar_request.reset();
    }
    removeAvatar(viewer, state);
}

void EnderSkullPlugin::refreshAvatar(endstone::Player &viewer, Viewer &state)
{
    if (!state.avatar_request && !state.avatar) {
        return;
    }
    const auto now = Clock::now();
    if (state.avatar) {
        if (now >= state.avatar->expires) {
            removeAvatar(viewer, state);
        }
        else if (!state.avatar->revealed && mFrame >= state.avatar->reveal_frame) {
            send(viewer, protocol::reveal(state.avatar->actor));
            state.avatar->revealed = true;
        }
    }
    if (!state.avatar_request) {
        return;
    }
    if (now >= state.avatar_request->expires) {
        clearAvatar(viewer, state);
        replyError(viewer, msg::kAvatarTimeout);
        return;
    }
    if (state.avatar_request->rejoin) {
        return;  // Sample the next arrival, not the current connection.
    }
    auto appearance = mAvatarCapture.take(avatarPlayerId(viewer));
    if (!appearance) {
        return;
    }

    const auto request = *state.avatar_request;
    state.avatar_request.reset();
    if (request.form == AvatarForm::Head && !state.head_mask && !request.give) {
        replyError(viewer, msg::kRejoinNoHeadMask);
        return;
    }
    if (request.give) {
        try {
            givePersonaHead(viewer, *appearance);
        }
        catch (const std::exception &error) {
            reportCreateError(viewer, error);
        }
        return;
    }
    showAvatar(viewer, state, std::move(appearance), request.ids, request.form, previewAnchor(viewer));
}

void EnderSkullPlugin::showAvatar(endstone::Player &viewer, Viewer &state,
                                  std::shared_ptr<const AvatarAppearance> appearance, AvatarSkinIds ids,
                                  AvatarForm form, AvatarAnchor anchor)
{
    const auto uuid = randomActorUuid();
    const auto actor = mNextActor++;
    const auto packets =
        protocol::spawnAvatar(uuid, actor, anchor.position, anchor.yaw, *appearance, ids, form);
    removeAvatar(viewer, state);
    // Persona pieces load asynchronously on the client. Avoid immediately showing its fallback skin.
    const auto delay = form == AvatarForm::Head && appearance->persona ? kAnimatedHeadRevealFrames : 1;
    state.avatar.emplace(uuid, actor, Clock::now() + kAvatarLifetime, appearance, anchor, ids, form,
                         mFrame + delay);
    for (const auto &packet : packets) {
        send(viewer, packet);
    }
    const auto language = serverLanguage(getServer());
    const auto detail = (form == AvatarForm::Head ? msg::kHeadOnly : msg::kFullBody).get(language);
    const auto skin_id = (ids == AvatarSkinIds::Original ? msg::kOriginalId : msg::kSeparateId).get(language);
    reply(viewer, msg::kAvatarShown, appearance->persona ? "Persona" : "Bedrock", detail, skin_id,
          kAvatarLifetime.count());
}

}  // namespace enderskull
