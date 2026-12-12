#include "server/Plugin.h"

#include "commands/Messages.h"
#include "display/AnimatedSkins.h"
#include "display/SceneSafety.h"
#include "protocol/Packets.h"
#include "server/DisplayPlayers.h"
#include "server/ServerAccess.h"

#include <filesystem>
#include <utility>

namespace enderskull {

namespace {

constexpr std::uint64_t kRefreshTicks = 5;

ChunkPos chunkPosition(const endstone::Chunk &chunk)
{
    return {chunk.getX(), chunk.getZ()};
}

}  // namespace

void EnderSkullPlugin::onEnable()
{
    auto &server = getServer();
    const auto *level = server.getLevel();
    if (server.getProtocolVersion() != protocol::kVersion || !level) {
        getLogger().warning(
            msg::kWorldRequired.get(serverLanguage(server), protocol::kGameVersion, protocol::kVersion));
        return;
    }

    std::filesystem::create_directories(getDataFolder());
    mStore.emplace(getDataFolder() / "skulls.sqlite3");
    std::error_code ec;
    mOfflineBedrock = std::filesystem::is_regular_file(getDataFolder() / "bedrock-offline.enabled", ec);
    if (mOfflineBedrock) {
        getLogger().info(msg::kOfflineEnabled.get(serverLanguage(server)));
    }
    for (auto *dimension : level->getDimensions()) {
        const auto id = dimensionKey(*dimension);
        for (const auto &chunk : dimension->getLoadedChunks()) {
            mChunks.load(id, chunkPosition(*chunk));
        }
    }
    for (const auto *player : server.getOnlinePlayers()) {
        mViewers[player->getUniqueId()].ready_frame = mFrame + 1;
        mWearAudience.addPlayer(*player);
        mStandDisplay.join(*player);
        mFrameDisplay.join(*player);
    }

    registerEvent(&EnderSkullPlugin::onPlace, *this, endstone::EventPriority::Monitor, true);
    registerEvent(&EnderSkullPlugin::onBreak, *this, endstone::EventPriority::Monitor, true);
    registerEvent(&EnderSkullPlugin::onChunkLoad, *this);
    registerEvent(&EnderSkullPlugin::onChunkUnload, *this);
    registerEvent(&EnderSkullPlugin::onJoin, *this);
    registerEvent(&EnderSkullPlugin::onQuit, *this);
    registerEvent(&EnderSkullPlugin::onDimension, *this);
    registerEvent(&EnderSkullPlugin::onRespawn, *this);
    registerEvent(&EnderSkullPlugin::onDisplayPacket, *this, endstone::EventPriority::Highest, true);
    // Observe the committed equipment and appearance; never rewrite inventory packets here.
    registerEvent(&EnderSkullPlugin::onAvatarPacket, *this, endstone::EventPriority::Monitor, true);
    mRefreshTask =
        server.getScheduler().runTaskTimer(*this, [this] { refresh(); }, kRefreshTicks, kRefreshTicks);
    mWearTask = server.getScheduler().runTaskTimer(*this, [this] { refreshDisplays(); }, 1, 1);
}

void EnderSkullPlugin::refreshDisplays()
{
    if (!mStore) {
        return;
    }
    Cleanup scenes;
    scenes.attempt([&] {
        AnimatedSkins skins(*mStore);
        DisplayPlayers players(getServer());
        scenes.attempt([&] { refreshWear(players, skins); });
        scenes.attempt([&] { mStandDisplay.refresh(players, skins, mNextActor); });
        scenes.attempt([&] { mFrameDisplay.refresh(players, mSceneBlocks, skins, mNextActor); });
    });
    reportRefresh(scenes);
}

void EnderSkullPlugin::onDisable()
{
    if (mRefreshTask) {
        mRefreshTask->cancel();
        mRefreshTask.reset();
    }
    if (mWearTask) {
        mWearTask->cancel();
        mWearTask.reset();
    }
    mBedrock.reset();
    mJava.reset();
    if (!mStore) {
        return;
    }
    Cleanup scenes;
    scenes.attempt([&] { mStandDisplay.clear(getServer()); });
    scenes.attempt([&] { mFrameDisplay.clear(getServer()); });
    scenes.attempt([&] {
        for (const auto *player : getServer().getOnlinePlayers()) {
            if (const auto it = mViewers.find(player->getUniqueId()); it != mViewers.end()) {
                scenes.attempt([&] { clearAvatar(*player, it->second); });
                scenes.attempt([&] { clearView(*player, it->second); });
                scenes.attempt([&] { clearWear(*player, it->second); });
            }
        }
    });
    mWearAudience.clear();
    mHadWorn = false;
    mAvatarCapture.clear();
    mClassicArms.clear();
    mAvatarRejoins.clear();
    mHeadMaskConnections.clear();
    try {
        commitPending();
    }
    catch (const std::exception &error) {
        getLogger().error(msg::kShutdownSaveFailed.get(serverLanguage(getServer()), error.what()));
    }
    mViewers.clear();
    mChunks.clear();
    mSceneBlocks.clear();
    mPending.clear();
    mStore.reset();

    try {
        scenes.rethrow();
    }
    catch (const std::exception &error) {
        getLogger().error(msg::kShutdownCleanupFailed.get(serverLanguage(getServer()), error.what()));
    }
    catch (...) {
        const auto language = serverLanguage(getServer());
        getLogger().error(msg::kShutdownCleanupFailed.get(language, msg::kUnknownError.get(language)));
    }
}

void EnderSkullPlugin::onDisplayPacket(endstone::PacketSendEvent &event)
{
    Cleanup scenes;
    scenes.attempt([&] { mStandDisplay.observe(event); });
    scenes.attempt([&] { mFrameDisplay.observe(event, mSceneBlocks); });
    reportRefresh(scenes);
}

void EnderSkullPlugin::reportRefresh(const Cleanup &scenes)
{
    try {
        scenes.rethrow();
    }
    catch (const std::exception &error) {
        getLogger().error(msg::kRefreshFailed.get(serverLanguage(getServer()), error.what()));
    }
    catch (...) {
        const auto language = serverLanguage(getServer());
        getLogger().error(msg::kRefreshFailed.get(language, msg::kUnknownError.get(language)));
    }
}

void EnderSkullPlugin::onChunkLoad(endstone::ChunkLoadEvent &event)
{
    const auto &chunk = event.getChunk();
    mSceneBlocks.invalidateAll();
    mChunks.load(dimensionKey(chunk.getDimension()), chunkPosition(chunk));
}

void EnderSkullPlugin::onChunkUnload(endstone::ChunkUnloadEvent &event)
{
    const auto &chunk = event.getChunk();
    const auto dimension = dimensionKey(chunk.getDimension());
    const auto pos = chunkPosition(chunk);
    mSceneBlocks.invalidateAll();
    mChunks.unload(dimension, pos);
    mFrameDisplay.unload(dimension, pos);
}

void EnderSkullPlugin::onJoin(endstone::PlayerJoinEvent &event)
{
    const auto &player = event.getPlayer();
    auto &viewer = mViewers[player.getUniqueId()];
    viewer.ready_frame = mFrame + 1;
    viewer.java_request.reset();
    viewer.bedrock_request.reset();
    viewer.head_mask = takeHeadMask(player);
    mWearAudience.addPlayer(player);
    mStandDisplay.join(player);
    mFrameDisplay.join(player);
    if (!mAvatarRejoins.empty()) {
        const auto id = avatarPlayerId(player);
        if (const auto it = mAvatarRejoins.find(id); it != mAvatarRejoins.end()) {
            viewer.avatar_request = it->second;
            mAvatarRejoins.erase(it);
        }
    }
}

void EnderSkullPlugin::onQuit(endstone::PlayerQuitEvent &event)
{
    const auto &player = event.getPlayer();
    mStandDisplay.forget(player);
    mFrameDisplay.forget(player);
    mClassicArms.erase(avatarPlayerId(player));
    mWearAudience.forgetPlayer(player);
    if (const auto it = mViewers.find(player.getUniqueId()); it != mViewers.end()) {
        if (const auto &request = it->second.avatar_request) {
            const auto id = avatarPlayerId(player);
            if (request->rejoin && Clock::now() < request->expires && mAvatarCapture.arm(id, id)) {
                auto retry = *request;
                retry.rejoin = false;
                mAvatarRejoins.insert_or_assign(id, retry);
            }
            else {
                mAvatarCapture.cancel(id);
            }
        }
        mViewers.erase(it);
    }
}

void EnderSkullPlugin::onDimension(endstone::PlayerDimensionChangeEvent &event)
{
    resetViewer(event.getPlayer());
}

void EnderSkullPlugin::onRespawn(endstone::PlayerRespawnEvent &event)
{
    resetViewer(event.getPlayer());
}

void EnderSkullPlugin::resetViewer(const endstone::Player &player)
{
    Cleanup scenes;
    scenes.attempt([&] { mWearAudience.addPlayer(player); });
    if (const auto it = mViewers.find(player.getUniqueId()); it != mViewers.end()) {
        auto &viewer = it->second;
        viewer.helmet.reset();
        viewer.dimension.clear();
        viewer.ready_frame = mFrame + 2;
        scenes.attempt([&] { clearAvatar(player, viewer); });
        scenes.attempt([&] { clearView(player, viewer); });
        scenes.attempt([&] { clearWear(player, viewer); });
    }
    reportRefresh(scenes);
}

}  // namespace enderskull

ENDSTONE_PLUGIN("enderskull", "0.9.0", enderskull::EnderSkullPlugin)
{
    description = "EnderSkull: Bedrock / Java / Persona";
    command("sk")
        .description("Get player heads and preview Persona appearances")
        // Bedrock 2225 resolves overlapping optional overloads too early. Dispatch a single grammar here.
        .usages("/sk [mode_or_player: str] [value: str] [player: str]")
        .aliases("enderskull")
        .permissions("enderskull.use");
    permission("enderskull.use")
        .description("Use EnderSkull commands")
        .default_(endstone::PermissionDefault::Operator);
    permission(enderskull::kAvatarPermission)
        .description("Preview Persona appearances and get Persona heads")
        .default_(endstone::PermissionDefault::Operator);
}
