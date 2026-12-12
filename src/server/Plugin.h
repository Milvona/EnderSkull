#pragma once

#include "appearance/Appearance.h"
#include "commands/LookupBatch.h"
#include "display/HeadView.h"
#include "display/Wear.h"
#include "lookup/BedrockLookup.h"
#include "lookup/JavaWorker.h"
#include "server/FrameDisplay.h"
#include "server/SceneBlocks.h"
#include "server/StandDisplay.h"
#include "server/WearAudience.h"
#include "storage/Store.h"
#include "world/ChunkCache.h"
#include "world/PendingHeads.h"

#include <chrono>
#include <endstone/endstone.hpp>
#include <exception>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>

namespace enderskull {

class AnimatedSkins;
class Cleanup;
class DisplayPlayers;

class EnderSkullPlugin : public endstone::Plugin {
  public:
    void onEnable() override;
    void onDisable() override;
    bool onCommand(endstone::CommandSender &sender, const endstone::Command &,
                   const std::vector<std::string> &args) override;

  private:
    using Clock = std::chrono::steady_clock;
    static constexpr std::uint64_t kAnimatedHeadRevealFrames = 4;

    struct AvatarAnchor {
        Point position;
        float yaw;
    };

    struct AvatarActor {
        ActorUuid uuid;
        ActorId actor;
        Clock::time_point expires;
        std::shared_ptr<const AvatarAppearance> appearance;
        AvatarAnchor anchor;
        AvatarSkinIds ids;
        AvatarForm form;
        std::uint64_t reveal_frame;
        bool revealed = false;
    };

    struct AvatarRequest {
        Clock::time_point expires;
        AvatarSkinIds ids;
        AvatarForm form;
        bool rejoin;
        bool give;
    };

    struct Viewer {
        WearView wear;
        HelmetWear helmet;
        HeadView view;
        std::string dimension;
        std::uint64_t ready_frame = 0;
        std::optional<JavaKey> java_request;
        std::optional<BedrockRequest> bedrock_request;
        std::optional<AvatarRequest> avatar_request;
        std::optional<AvatarActor> avatar;
        bool head_mask = false;
    };

    struct PlacedSkins;

    static AvatarAnchor previewAnchor(const endstone::Player &viewer);
    static void clearView(const endstone::Player &viewer, Viewer &state);
    void onDisplayPacket(endstone::PacketSendEvent &event);
    void onChunkLoad(endstone::ChunkLoadEvent &event);
    void onChunkUnload(endstone::ChunkUnloadEvent &event);
    void onJoin(endstone::PlayerJoinEvent &event);
    void onQuit(endstone::PlayerQuitEvent &event);
    void onDimension(endstone::PlayerDimensionChangeEvent &event);
    void onRespawn(endstone::PlayerRespawnEvent &event);
    void resetViewer(const endstone::Player &player);
    void refreshDisplays();
    void reportRefresh(const Cleanup &scenes);
    void reportCreateError(endstone::CommandSender &sender, const std::exception &error);
    void requestBedrock(endstone::Player &player, const std::string &name);
    void requestJava(endstone::Player &player, JavaSource source, std::string_view value);
    void deliverLookups(std::span<endstone::Player *const> players);
    void giveBedrockHead(endstone::Player &player, const endstone::Player &source);
    void giveHead(endstone::Player &player, const Texture &texture, std::string_view title);
    void givePersonaHead(endstone::Player &player, const AvatarAppearance &appearance);
    static void giveHeadItem(endstone::Player &player, const std::string &key, std::string_view title);
    void handleAvatar(endstone::Player &viewer, const std::vector<std::string> &args);
    void onAvatarPacket(endstone::PacketSendEvent &event);
    bool takeHeadMask(const endstone::Player &player);
    static void removeAvatar(const endstone::Player &viewer, Viewer &state);
    void clearAvatar(const endstone::Player &viewer, Viewer &state);
    void refreshAvatar(endstone::Player &viewer, Viewer &state);
    void showAvatar(endstone::Player &viewer, Viewer &state,
                    std::shared_ptr<const AvatarAppearance> appearance, AvatarSkinIds ids, AvatarForm form,
                    AvatarAnchor anchor);
    void readHelmet(const endstone::Player &player, HelmetWear &state, AnimatedSkins &skins);
    static void removeWear(const endstone::Player &player, const WearActor &actor);
    static void clearWear(const endstone::Player &player, Viewer &state);
    void refreshWear(DisplayPlayers &players, AnimatedSkins &skins);
    void onPlace(endstone::BlockPlaceEvent &event);
    void onBreak(endstone::BlockBreakEvent &event);
    void commitPending();
    void refresh();
    void refreshViewer(const endstone::Player &player, Viewer &state, std::string_view version,
                       PlacedSkins &skins);

    std::optional<Store> mStore;
    std::optional<JavaWorker> mJava;
    std::optional<BedrockWorker> mBedrock;
    bool mOfflineBedrock = false;
    std::shared_ptr<endstone::Task> mRefreshTask, mWearTask;
    WearAudience mWearAudience;
    StandDisplay mStandDisplay;
    FrameDisplay mFrameDisplay;
    std::uint64_t mWearTick = 0, mWearRevision = 0;
    bool mHadWorn = false;
    PendingHeads mPending;
    ChunkCache mChunks;
    SceneBlocks mSceneBlocks{mChunks};
    AvatarCapture mAvatarCapture;
    ClassicArmHints mClassicArms;
    std::map<ActorUuid, AvatarRequest> mAvatarRejoins;
    std::unordered_map<endstone::SocketAddress, Clock::time_point> mHeadMaskConnections;
    std::unordered_map<endstone::UUID, Viewer> mViewers;
    std::uint64_t mFrame = 0;
    ActorId mNextActor = protocol::kFirstSyntheticActor;
};

}  // namespace enderskull
