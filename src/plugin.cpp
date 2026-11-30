#include "appearance.h"
#include "bedrock_lookup.h"
#include "chunk_cache.h"
#include "java_worker.h"
#include "packets.h"
#include "wear.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <endstone/endstone.hpp>
#include <exception>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace enderskull {
namespace {

constexpr auto kHeadItem = endstone::ItemTypeId::minecraft("player_head");
constexpr std::string_view kHeadBlock = "minecraft:player_head";
const std::string kSkinTag = "EnderSkull";
constexpr std::uint64_t kRefreshTicks = 5;
constexpr int kRadius = 24;
constexpr std::size_t kMaxVisible = 16;
constexpr ActorId kFirstActor = ActorId{1} << 61;
constexpr auto kAvatarWait = std::chrono::seconds(45);
constexpr auto kAvatarRejoinWait = std::chrono::seconds(60);
constexpr auto kAvatarLifetime = std::chrono::seconds(60);
constexpr auto kPackHandshakeLifetime = std::chrono::seconds(90);
constexpr std::uint64_t kPersonaHeadRevealFrames = 4;
constexpr std::uint64_t kWearReconcileTicks = 20;
constexpr std::size_t kWearViewLimit = 8;

using Clock = std::chrono::steady_clock;
using PlacementKey = std::pair<std::string, BlockPos>;
struct FrameSkin {
    std::optional<std::string> stored;
    std::optional<std::string> animated;
    std::optional<HeadModel> model;
    bool prepared = false;
};

using FrameSkins = std::unordered_map<std::string, FrameSkin>;

struct PendingChange {
    bool expect_head;
    std::optional<Head> placement;
};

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

class WearAudience {
  public:
    void addPlayer(const endstone::Player &player)
    {
        const auto unique = player.getId();
        const auto runtime = player.getRuntimeId();
        const std::scoped_lock lock(mutex_);
        if (const auto it = ids_.find(unique); it != ids_.end() && it->second != runtime) {
            forgetRuntime(it->second);
        }
        ids_.insert_or_assign(unique, runtime);
        equipment_.watch(runtime);  // Join, respawn or dimension change: re-read the committed slot.
    }

    void forgetPlayer(const endstone::Player &player)
    {
        const auto unique = player.getId();
        const auto address = player.getAddress();
        const std::scoped_lock lock(mutex_);
        if (const auto it = ids_.find(unique); it != ids_.end()) {
            forgetRuntime(it->second);
            ids_.erase(it);
        }
        viewers_.erase(address);
    }

    void observe(protocol::PacketId id, const endstone::SocketAddress &address, std::string_view payload)
    {
        if (address.getHostname().empty() || !address.getPort()) {
            return;
        }
        if (id == protocol::PacketId::MobArmorEquipment) {
            if (const auto owner = protocol::armorOwnerRuntimeId(payload)) {
                const std::scoped_lock lock(mutex_);
                equipment_.mark(*owner);  // The payload names the wearer, not the packet recipient.
            }
        }
        else if (id == protocol::PacketId::AddPlayer) {
            const auto runtime = protocol::addedPlayerRuntimeId(payload);
            if (!runtime || !*runtime || *runtime >= static_cast<std::uint64_t>(kFirstActor)) {
                return;  // Do not track our own synthetic avatars.
            }
            const std::scoped_lock lock(mutex_);
            auto it = viewers_.find(address);
            if (it == viewers_.end() && viewers_.size() < 256) {
                it = viewers_.try_emplace(address).first;
            }
            if (it != viewers_.end() && it->second.size() < 256) {
                it->second.insert(*runtime);
            }
        }
        else if (id == protocol::PacketId::RemoveActor) {
            const auto unique = protocol::removedActorId(payload);
            if (!unique || *unique >= kFirstActor) {
                return;
            }
            const std::scoped_lock lock(mutex_);
            const auto net = ids_.find(*unique);
            const auto it = viewers_.find(address);
            if (net != ids_.end() && it != viewers_.end()) {
                it->second.erase(net->second);
            }
        }
        else if (id == protocol::PacketId::ChangeDimension) {
            const std::scoped_lock lock(mutex_);
            viewers_.erase(address);
        }
    }

    [[nodiscard]] bool sees(const endstone::SocketAddress &address, std::uint64_t runtime) const
    {
        const std::scoped_lock lock(mutex_);
        const auto it = viewers_.find(address);
        return it != viewers_.end() && it->second.contains(runtime);
    }

    [[nodiscard]] EquipmentChanges::Ids takeEquipmentChanges()
    {
        const std::scoped_lock lock(mutex_);
        return equipment_.take();
    }

    void clear()
    {
        const std::scoped_lock lock(mutex_);
        viewers_.clear();
        ids_.clear();
        equipment_ = {};
    }

  private:
    void forgetRuntime(std::uint64_t runtime)
    {
        equipment_.forget(runtime);
        for (auto &[address, known] : viewers_) {
            known.erase(runtime);
        }
    }

    mutable std::mutex mutex_;
    EquipmentChanges equipment_;
    std::unordered_map<ActorId, std::uint64_t> ids_;
    std::unordered_map<endstone::SocketAddress, std::unordered_set<std::uint64_t>> viewers_;
};

struct BedrockRequest {
    std::string key;
    std::string display_name;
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

std::string dimensionKey(const endstone::Dimension &dimension)
{
    return dimension.getLevel().getName() + ':' + dimension.getName();
}

template <typename Block> BlockPos blockPosition(const Block &block)
{
    return {block.getX(), block.getY(), block.getZ()};
}

ChunkPos chunkPosition(const endstone::Chunk &chunk)
{
    return {chunk.getX(), chunk.getZ()};
}

bool hasHead(endstone::Dimension &dimension, BlockPos pos)
{
    const auto block = dimension.getBlockAt(pos.x, pos.y, pos.z);
    return block && block->getType() == kHeadBlock;
}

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

void removeHeadActor(const endstone::Player &viewer, const HeadActor &actor)
{
    if (!actor.list_entry) {
        send(viewer, protocol::remove(actor.id));
        return;
    }
    for (const auto &packet : protocol::despawnAvatar(*actor.list_entry, actor.id)) {
        send(viewer, packet);
    }
}

void clearView(const endstone::Player &viewer, Viewer &state)
{
    state.view.clear([&viewer](const HeadActor &actor) { removeHeadActor(viewer, actor); });
}

AvatarAnchor previewAnchor(const endstone::Player &viewer)
{
    const auto location = viewer.getLocation();
    const auto yaw = location.getYaw();
    const auto angle = yaw * (std::numbers::pi_v<float> / 180.0F);
    constexpr float distance = 3.0F;
    return {{location.getX() - std::sin(angle) * distance, location.getY(),
             location.getZ() + std::cos(angle) * distance},
            yaw + 180.0F};
}

void sendUsage(endstone::CommandSender &sender)
{
    sender.sendMessage("/ensk — 自己的 Bedrock 头颅");
    sender.sendMessage("/ensk bedrock [Xbox 昵称] — 在线直接获取；离线需服主开启查询");
    sender.sendMessage("/ensk java <用户名> — Java 玩家头颅，无需在线");
    sender.sendMessage("/ensk texture <哈希或 Mojang URL> — Java 材质头颅");
    sender.sendMessage("/ensk avatar [在线玩家名] — 试验性全身外观预览");
    sender.sendMessage("/ensk avatar head|full — 切换预览；head 需要服务器下发遮罩资源包");
    sender.sendMessage("/ensk avatar give [在线玩家名] — 发放可放置的 Persona 头颅");
    sender.sendMessage("/ensk avatar original|named — 对照当前预览的皮肤 ID；avatar clear 清除");
    sender.sendMessage("/ensk avatar rejoin — 重连时采集自己当前的外观，不用换肤");
    sender.sendMessage("将 Persona 头颅放入头盔槽即可佩戴；自定义外观只向旁观者显示。");
}

std::string_view javaErrorText(JavaError error)
{
    switch (error) {
    case JavaError::UnknownPlayer:
        return "找不到该 Java 玩家。";
    case JavaError::NoSkin:
        return "该账户没有可用的公开 Java 皮肤。";
    case JavaError::MissingTexture:
        return "找不到该 Mojang 材质。";
    case JavaError::InvalidTexture:
        return "该材质不是可用的 64×32 或 64×64 Java 皮肤 PNG。";
    case JavaError::Unavailable:
        return "Mojang 查询暂不可用或已超时，请稍后重试。";
    }
    return "查询 Java 皮肤失败。";
}

std::string_view bedrockErrorText(BedrockError error)
{
    switch (error) {
    case BedrockError::InvalidGamertag:
        return "请输入完整的 Xbox 昵称；有空格时加双引号，有 #编号时一并输入。";
    case BedrockError::UnknownGamertag:
        return "没有查到该 Xbox 昵称，请核对拼写和 #编号。";
    case BedrockError::NoModel:
        return "已找到 Xbox 账号，但没有可用的公开 Bedrock 模型。";
    case BedrockError::UnsupportedModel:
        return "此公开模型的头部格式暂不支持，未用平面头像替代。";
    case BedrockError::ResolverUnavailable:
        return "Xbox 昵称查询暂不可用，请稍后重试。";
    case BedrockError::ModelUnavailable:
        return "公开 Bedrock 模型查询暂不可用或已超时，请稍后重试。";
    }
    return "查询 Bedrock 头颅失败。";
}

}  // namespace

class EnderSkullPlugin : public endstone::Plugin {
  public:
    void onEnable() override
    {
        auto &server = getServer();
        const auto *level = server.getLevel();
        if (server.getProtocolVersion() != protocol::kVersion || !level) {
            getLogger().warning("EnderSkull requires a loaded Bedrock {} world (protocol {}).",
                                protocol::kGameVersion, protocol::kVersion);
            return;
        }

        std::filesystem::create_directories(getDataFolder());
        store_.emplace(getDataFolder() / "skulls.sqlite3");
        std::error_code ec;
        offline_bedrock_ = std::filesystem::is_regular_file(getDataFolder() / "bedrock-offline.enabled", ec);
        if (offline_bedrock_) {
            getLogger().info("Offline Bedrock lookup enabled (Geyser XUID resolution, Minecraft model).");
        }
        for (auto *dimension : level->getDimensions()) {
            const auto id = dimensionKey(*dimension);
            for (const auto &chunk : dimension->getLoadedChunks()) {
                chunks_.load(id, chunkPosition(*chunk));
            }
        }
        for (const auto *player : server.getOnlinePlayers()) {
            viewers_[player->getUniqueId()].ready_frame = frame_ + 1;
            wear_audience_.addPlayer(*player);
        }

        registerEvent(&EnderSkullPlugin::onPlace, *this, endstone::EventPriority::Monitor, true);
        registerEvent(&EnderSkullPlugin::onBreak, *this, endstone::EventPriority::Monitor, true);
        registerEvent(&EnderSkullPlugin::onChunkLoad, *this);
        registerEvent(&EnderSkullPlugin::onChunkUnload, *this);
        registerEvent(&EnderSkullPlugin::onJoin, *this);
        registerEvent(&EnderSkullPlugin::onQuit, *this);
        registerEvent(&EnderSkullPlugin::onDimension, *this);
        registerEvent(&EnderSkullPlugin::onRespawn, *this);
        ensureAvatarListener();  // Observe committed equipment and visibility; never edit inventory packets.
        refresh_task_ =
            server.getScheduler().runTaskTimer(*this, [this] { refresh(); }, kRefreshTicks, kRefreshTicks);
        wear_task_ = server.getScheduler().runTaskTimer(*this, [this] { refreshWear(); }, 1, 1);
    }

    void onDisable() override
    {
        if (refresh_task_) {
            refresh_task_->cancel();
            refresh_task_.reset();
        }
        if (wear_task_) {
            wear_task_->cancel();
            wear_task_.reset();
        }
        bedrock_.reset();
        java_.reset();
        if (!store_) {
            return;
        }
        for (const auto *player : getServer().getOnlinePlayers()) {
            if (const auto it = viewers_.find(player->getUniqueId()); it != viewers_.end()) {
                clearAvatar(*player, it->second);
                clearView(*player, it->second);
                clearWear(*player, it->second);
            }
        }
        wear_audience_.clear();
        had_worn_ = false;
        avatar_capture_.clear();
        avatar_rejoins_.clear();
        {
            const std::scoped_lock lock(pack_mutex_);
            head_mask_connections_.clear();
        }
        avatar_listener_ = false;
        try {
            commitPending();
        }
        catch (const std::exception &error) {
            getLogger().error("Could not save pending EnderSkull changes on shutdown: {}", error.what());
        }
        viewers_.clear();
        chunks_.clear();
        pending_.clear();
        store_.reset();
    }

    bool onCommand(endstone::CommandSender &sender, const endstone::Command &,
                   const std::vector<std::string> &args) override
    {
        const auto mode = args.empty() ? std::string_view{} : std::string_view(args.front());
        if (mode == "help") {
            sendUsage(sender);
            return true;
        }
        auto *player = sender.asPlayer();
        if (!player) {
            sender.sendErrorMessage("请在游戏内使用该指令。");
            return true;
        }
        if (!store_ || !protocol::supports(player->getGameVersion())) {
            sender.sendErrorMessage("当前仅支持 Bedrock {}。", protocol::kGameVersion);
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
                sender.sendErrorMessage("找不到该在线 Bedrock 玩家。");
            }
        }
        catch (const std::exception &error) {
            reportCreateError(sender, error);
        }
        return true;
    }

  private:
    void reportCreateError(endstone::CommandSender &sender, const std::exception &error)
    {
        getLogger().error("Could not create EnderSkull: {}", error.what());
        sender.sendErrorMessage("生成头颅失败，请查看服务端日志。");
    }

    void readHelmet(const endstone::Player &player, HelmetWear &state)
    {
        auto key = skullSkinKey(player.getInventory().getHelmet());
        if (key && !isPersonaKey(*key)) {
            key.reset();
        }
        state.update(std::move(key), wear_revision_, [&](std::string_view id) {
            const auto snapshot = store_->loadPersona(id);
            return snapshot ? prepareAnimatedPersona(id, *snapshot) : std::nullopt;
        });
    }

    static void removeWear(const endstone::Player &player, const WearActor &actor)
    {
        for (const auto &packet : protocol::despawnAvatar(actor.uuid, actor.id)) {
            send(player, packet);
        }
    }

    static void clearWear(const endstone::Player &player, Viewer &state)
    {
        state.wear.clear([&](const WearActor &actor) { removeWear(player, actor); });
    }

    void refreshWear()
    {
        ++wear_tick_;
        const bool reconcile = wear_tick_ % kWearReconcileTicks == 0;
        const auto dirty = wear_audience_.takeEquipmentChanges();
        if (!reconcile && dirty.empty() && !had_worn_) {
            return;
        }
        const bool previously_worn = std::exchange(had_worn_, false);
        try {
            const auto players = getServer().getOnlinePlayers();
            struct Target {
                std::uint64_t id;
                endstone::SocketAddress address;
                std::string dimension;
                Point feet;
                WearTarget wear;
            };
            std::vector<Target> active;
            for (const auto *owner : players) {
                const auto it = viewers_.find(owner->getUniqueId());
                if (it == viewers_.end() || !owner->isValid() || owner->isDead()) {
                    continue;
                }
                const auto runtime = owner->getRuntimeId();
                auto &helmet = it->second.helmet;
                if (reconcile || dirty.contains(runtime)) {
                    readHelmet(*owner, helmet);
                }
                if (!helmet.visual()) {
                    continue;
                }
                had_worn_ = true;
                if (it->second.ready_frame > frame_ || owner->isSneaking() || owner->isGliding() ||
                    owner->isFlying() || owner->isInWater() || owner->isInLava() ||
                    owner->getGameMode() == endstone::GameMode::Spectator) {
                    continue;
                }
                const auto address = owner->getAddress();
                const auto location = owner->getLocation();
                const Point feet{location.getX(), location.getY(), location.getZ()};
                const auto pose = wearPose(feet, location.getPitch(), location.getYaw());
                if (pose && !address.getHostname().empty() && address.getPort() != 0) {
                    active.push_back({runtime, address, dimensionKey(owner->getDimension()), feet,
                                      {helmet.revision(), *pose, *helmet.visual()}});
                }
            }
            if (!previously_worn && !had_worn_) {
                return;
            }
            for (const auto *viewer : players) {
                const auto it = viewers_.find(viewer->getUniqueId());
                if (it == viewers_.end() || it->second.ready_frame > frame_ ||
                    !protocol::supports(viewer->getGameVersion())) {
                    continue;
                }
                const auto here = viewer->getLocation();
                const Point position{here.getX(), here.getY(), here.getZ()};
                const auto dimension = dimensionKey(viewer->getDimension());
                const auto address = viewer->getAddress();
                const auto viewer_id = viewer->getRuntimeId();
                WearTargets targets;
                for (const auto &target : active) {
                    // No wearer or same-connection split-screen recipient ever gets this fake actor.
                    if (!otherWearClient(viewer_id, target.id, target.address == address) ||
                        target.dimension != dimension || distanceSquared(position, target.feet) > kRadius * kRadius ||
                        !wear_audience_.sees(address, target.id)) {
                        continue;
                    }
                    targets.emplace(target.id, target.wear);
                    if (targets.size() == kWearViewLimit) {
                        break;
                    }
                }
                it->second.wear.refresh(
                    viewer_id, targets, next_actor_, wear_tick_,
                    [&](ActorId id, const WearTarget &target) {
                        const WearActor actor{randomActorUuid(), id};
                        for (const auto &packet : protocol::spawnWornPersona(actor.uuid, id, target.pose, target.skin)) {
                            send(*viewer, packet);
                        }
                        return actor;
                    },
                    [&](ActorId id, const WearPose &pose) { send(*viewer, protocol::moveWornPersona(id, pose)); },
                    [&](ActorId id) { send(*viewer, protocol::reveal(id)); },
                    [&](ActorId id) {
                        for (const auto &packet : protocol::animatePersonaHead(id)) {
                            send(*viewer, packet);
                        }
                    },
                    [&](const WearActor &actor) { removeWear(*viewer, actor); });
            }
        }
        catch (const std::exception &error) {
            had_worn_ = true;
            getLogger().error("Could not refresh EnderSkull wear: {}", error.what());
        }
    }

    void handleAvatar(endstone::Player &viewer, const std::vector<std::string> &args)
    {
        if (!viewer.hasPermission("enderskull.avatar")) {
            viewer.sendErrorMessage("你没有外观预览权限。");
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
        const auto it = viewers_.find(viewer.getUniqueId());
        if (it == viewers_.end() || it->second.ready_frame > frame_) {
            viewer.sendErrorMessage("客户端尚未就绪，请稍后重试。");
            return;
        }
        auto &state = it->second;
        if (clear) {
            clearAvatar(viewer, state);
            viewer.sendMessage("已清除外观预览或等待请求。");
            return;
        }

        if (form == AvatarForm::Head && !state.head_mask && !give) {
            viewer.sendErrorMessage(
                "本次连接未加载必需的 EnderSkull Head Mask 资源包。请检查服务器配置后重连。");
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
            viewer.sendErrorMessage("找不到该在线 Bedrock 玩家。");
            return;
        }
        ensureAvatarListener();
        if (!avatar_capture_.arm(avatarPlayerId(viewer), avatarPlayerId(*source))) {
            viewer.sendErrorMessage("外观预览采集队列已满，请稍后重试。");
            return;
        }
        state.avatar_request.emplace(Clock::now() + (rejoin ? kAvatarRejoinWait : kAvatarWait), ids, form,
                                     rejoin, give);
        removeAvatar(viewer, state);
        if (rejoin) {
            viewer.sendMessage("请在 60 秒内退出并重进服务器。只采集你当前外观，不需要换肤。");
        }
        else {
            viewer.sendMessage(
                "等待 {} 的皮肤广播（45 秒）。请让来源玩家切换到实验皮肤，或让另一客户端进服。",
                source->getName());
        }
    }

    void ensureAvatarListener()
    {
        if (!avatar_listener_) {
            registerEvent(&EnderSkullPlugin::onAvatarPacket, *this, endstone::EventPriority::Monitor, true);
            avatar_listener_ = true;
        }
    }

    void onAvatarPacket(endstone::PacketSendEvent &event)
    {
        const auto id = static_cast<protocol::PacketId>(event.getPacketId());
        if (event.getSubClientId() == 0 &&
            (id == protocol::PacketId::MobArmorEquipment || id == protocol::PacketId::AddPlayer ||
             id == protocol::PacketId::RemoveActor || id == protocol::PacketId::ChangeDimension)) {
            wear_audience_.observe(id, event.getAddress(), event.getPayload());
        }
        if (id == protocol::PacketId::PlayerList || id == protocol::PacketId::PlayerSkin) {
            avatar_capture_.observe(id, event.getPayload());
        }
        else if (id == protocol::PacketId::ResourcePackStack && event.getSubClientId() == 0) {
            const auto address = event.getAddress();
            if (address.getHostname().empty() || address.getPort() == 0) {
                return;
            }
            const std::scoped_lock lock(pack_mutex_);
            const auto now = Clock::now();
            std::erase_if(head_mask_connections_, [&](const auto &entry) { return entry.second <= now; });
            head_mask_connections_.erase(address);
            if (head_mask_connections_.size() < 256 && protocol::requiresHeadMaskPack(event.getPayload())) {
                head_mask_connections_.emplace(address, now + kPackHandshakeLifetime);
            }
        }
    }

    bool takeHeadMask(const endstone::Player &player)
    {
        const std::scoped_lock lock(pack_mutex_);
        auto connection = head_mask_connections_.extract(player.getAddress());
        return !connection.empty() && connection.mapped() > Clock::now();
    }

    static void removeAvatar(const endstone::Player &viewer, Viewer &state)
    {
        if (!state.avatar) {
            return;
        }
        const auto old = *state.avatar;
        state.avatar.reset();
        for (const auto &packet : protocol::despawnAvatar(old.uuid, old.actor)) {
            send(viewer, packet);
        }
    }

    void clearAvatar(const endstone::Player &viewer, Viewer &state)
    {
        if (state.avatar_request) {
            avatar_capture_.cancel(avatarPlayerId(viewer));
            state.avatar_request.reset();
        }
        removeAvatar(viewer, state);
    }

    void refreshAvatar(endstone::Player &viewer, Viewer &state)
    {
        if (!state.avatar_request && !state.avatar) {
            return;
        }
        const auto now = Clock::now();
        if (state.avatar) {
            if (now >= state.avatar->expires) {
                removeAvatar(viewer, state);
            }
            else if (!state.avatar->revealed && frame_ >= state.avatar->reveal_frame) {
                send(viewer, protocol::reveal(state.avatar->actor));
                state.avatar->revealed = true;
            }
        }
        if (!state.avatar_request) {
            return;
        }
        if (now >= state.avatar_request->expires) {
            clearAvatar(viewer, state);
            viewer.sendErrorMessage("未收到该玩家可用的外观广播。请重新请求并让来源玩家切换皮肤。");
            return;
        }
        if (state.avatar_request->rejoin) {
            return;  // Sample the next arrival, not the current connection.
        }
        auto appearance = avatar_capture_.take(avatarPlayerId(viewer));
        if (!appearance) {
            return;
        }

        const auto request = *state.avatar_request;
        state.avatar_request.reset();
        if (request.form == AvatarForm::Head && !state.head_mask && !request.give) {
            viewer.sendErrorMessage("重连时未加载头部遮罩资源包，未生成 Persona 头颅或预览。");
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

    void showAvatar(endstone::Player &viewer, Viewer &state,
                    std::shared_ptr<const AvatarAppearance> appearance, AvatarSkinIds ids, AvatarForm form,
                    AvatarAnchor anchor)
    {
        const auto uuid = randomActorUuid();
        const auto actor = next_actor_++;
        const auto packets =
            protocol::spawnAvatar(uuid, actor, anchor.position, anchor.yaw, *appearance, ids, form);
        removeAvatar(viewer, state);
        // Persona pieces load asynchronously on the client. Avoid immediately showing its fallback skin.
        const auto delay = form == AvatarForm::Head && appearance->persona ? kPersonaHeadRevealFrames : 1;
        state.avatar.emplace(uuid, actor, Clock::now() + kAvatarLifetime, appearance, anchor, ids, form,
                             frame_ + delay);
        for (const auto &packet : packets) {
            send(viewer, packet);
        }
        viewer.sendMessage("已发送 {} {}预览（{}，60 秒）。仅你可见，不写入存档。",
                           appearance->persona ? "Persona" : "Bedrock",
                           form == AvatarForm::Head ? "头部" : "全身",
                           ids == AvatarSkinIds::Original ? "原 ID" : "独立 ID");
    }

    void requestBedrock(endstone::Player &player, const std::string &name)
    {
        if (!offline_bedrock_) {
            player.sendErrorMessage("找不到该在线玩家，服务器尚未开启离线 Bedrock 查询。");
            return;
        }
        auto key = bedrockGamertag(name);
        if (!key) {
            player.sendErrorMessage("{}", bedrockErrorText(BedrockError::InvalidGamertag));
            return;
        }
        const auto it = viewers_.find(player.getUniqueId());
        if (it == viewers_.end()) {
            player.sendErrorMessage("客户端尚未就绪，请稍后重试。");
            return;
        }
        if (it->second.bedrock_request) {
            player.sendMessage("已有 Bedrock 头颅请求正在处理。");
            return;
        }
        if (!bedrock_) {
            bedrock_.emplace();
        }
        if (!bedrock_->submit(*key)) {
            player.sendErrorMessage("Bedrock 查询队列已满，请稍后重试。");
            return;
        }
        it->second.bedrock_request = BedrockRequest{std::move(*key), name};
        player.sendMessage("正在查询离线 Bedrock 外观…");
    }

    void deliverBedrock()
    {
        if (!bedrock_) {
            return;
        }
        const auto completed = bedrock_->takeCompleted();
        if (completed.empty()) {
            return;
        }
        for (auto *player : getServer().getOnlinePlayers()) {
            const auto viewer = viewers_.find(player->getUniqueId());
            if (viewer == viewers_.end() || !viewer->second.bedrock_request) {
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
                    if (const auto id = store_->saveModel(*model)) {
                        giveHeadItem(*player, *id, name + " 的头颅");
                    }
                    else {
                        player->sendErrorMessage("Bedrock 模型无法保存，没有发放物品。");
                    }
                }
                else {
                    player->sendErrorMessage("{}", bedrockErrorText(std::get<BedrockError>(result->result)));
                }
            }
            catch (const std::exception &error) {
                reportCreateError(*player, error);
            }
        }
    }

    void requestJava(endstone::Player &player, JavaSource source, std::string_view value)
    {
        auto key = makeJavaKey(source, value);
        if (!key) {
            player.sendErrorMessage(source == JavaSource::Player
                                        ? "Java 用户名只接受 1–16 位英文字母、数字或下划线。"
                                        : "请输入 Mojang 材质哈希或 textures.minecraft.net 的材质 URL。");
            return;
        }
        const auto it = viewers_.find(player.getUniqueId());
        if (it == viewers_.end()) {
            player.sendErrorMessage("客户端尚未就绪，请稍后重试。");
            return;
        }
        if (it->second.java_request) {
            player.sendMessage("已有 Java 头颅请求正在处理。");
            return;
        }
        if (!java_) {
            java_.emplace();
        }
        if (!java_->submit(*key)) {
            player.sendErrorMessage("Java 查询队列已满，请稍后重试。");
            return;
        }
        it->second.java_request = std::move(*key);
        player.sendMessage("正在查询 Java 皮肤…");
    }

    void deliverJava()
    {
        if (!java_) {
            return;
        }
        const auto completed = java_->takeCompleted();
        if (completed.empty()) {
            return;
        }
        for (auto *player : getServer().getOnlinePlayers()) {
            const auto it = viewers_.find(player->getUniqueId());
            if (it == viewers_.end() || !it->second.java_request) {
                continue;
            }
            const auto result = std::ranges::find(completed, *it->second.java_request, &JavaCompletion::key);
            if (result == completed.end()) {
                continue;
            }
            it->second.java_request.reset();
            try {
                if (const auto *skin = std::get_if<JavaSkin>(&result->result)) {
                    giveHead(*player, skin->texture,
                             skin->player_name.empty() ? "Java 材质头颅" : skin->player_name + " 的头颅");
                }
                else {
                    player->sendErrorMessage("{}", javaErrorText(std::get<JavaError>(result->result)));
                }
            }
            catch (const std::exception &error) {
                reportCreateError(*player, error);
            }
        }
    }

    void giveBedrockHead(endstone::Player &player, const endstone::Player &source)
    {
        const auto skin = source.getSkin();
        const auto &image = skin.getImage();
        const auto texture =
            captureTexture(image.getData(), image.getWidth(), image.getHeight(), image.getDepth());
        if (texture) {
            giveHead(player, *texture, source.getName() + " 的头颅");
        }
        else {
            player.sendErrorMessage("仅支持使用标准 UV 的 64×32、64×64、128×128 皮肤。");
        }
    }

    void giveHead(endstone::Player &player, const Texture &texture, const std::string &title)
    {
        store_->saveSkin(texture);
        giveHeadItem(player, texture.key, title);
    }

    void givePersonaHead(endstone::Player &player, const AvatarAppearance &appearance)
    {
        if (!appearance.persona) {
            player.sendErrorMessage("这不是 Persona 外观。普通皮肤请用 /ensk bedrock。");
            return;
        }
        const auto key = store_->savePersona(appearance);
        if (!key) {
            player.sendErrorMessage("这份 Persona 外观无法保存，没有发放物品。");
            return;
        }
        giveHeadItem(player, *key, "Persona 头颅");
    }

    static void giveHeadItem(endstone::Player &player, const std::string &key, const std::string &title)
    {
        endstone::ItemStack item(kHeadItem);
        if (auto meta = item.getItemMeta()) {
            meta->setDisplayName(title);
            item.setItemMeta(meta.get());
        }
        auto tag = item.getNbt();
        tag.insert_or_assign(kSkinTag, endstone::StringTag(key));
        item.setNbt(tag);
        if (player.getInventory().addItem(std::move(item)).empty()) {
            player.sendMessage("已发放：{}", title);
        }
        else {
            player.sendErrorMessage("背包已满。");
        }
    }

    void onPlace(endstone::BlockPlaceEvent &event)
    {
        // Endstone exposes the proposed placement before Bedrock mutates the block.
        const auto &block = event.getBlockPlacedState();
        if (block.getType() != kHeadBlock) {
            return;
        }
        const auto pos = blockPosition(block);
        std::optional<Head> placement;
        if (auto skin = skullSkinKey(event.getPlayer().getInventory().getItemInMainHand());
            skin && store_->hasSkin(*skin)) {
            const auto &against = event.getBlockAgainst();
            const auto yaw = event.getPlayer().getLocation().getYaw();
            placement =
                Head{std::move(*skin), headFacing(yaw, pos.x - against.getX(), pos.z - against.getZ())};
        }
        pending_.insert_or_assign({dimensionKey(block.getDimension()), pos},
                                  PendingChange{true, std::move(placement)});
    }

    void onBreak(endstone::BlockBreakEvent &event)
    {
        const auto &block = event.getBlock();
        if (block.getType() == kHeadBlock) {
            pending_.insert_or_assign({dimensionKey(block.getDimension()), blockPosition(block)},
                                      PendingChange{false, std::nullopt});
        }
    }

    void commitPending()
    {
        const auto *level = getServer().getLevel();
        if (pending_.empty() || !level) {
            return;
        }
        std::map<std::string, endstone::Dimension *> dimensions;
        for (auto *dimension : level->getDimensions()) {
            dimensions.emplace(dimensionKey(*dimension), dimension);
        }
        for (auto it = pending_.begin(); it != pending_.end();) {
            const auto &[key, change] = *it;
            const auto &[dimension, pos] = key;
            if (const auto found = dimensions.find(dimension);
                found != dimensions.end() && chunks_.contains(dimension, chunkPosition(pos)) &&
                hasHead(*found->second, pos) == change.expect_head) {
                if (change.placement) {
                    store_->setHead(dimension, pos, *change.placement);
                }
                else {
                    store_->eraseHead(dimension, pos);
                }
                chunks_.invalidate(dimension, chunkPosition(pos));
            }
            it = pending_.erase(it);
        }
    }

    void onChunkLoad(endstone::ChunkLoadEvent &event)
    {
        const auto &chunk = event.getChunk();
        chunks_.load(dimensionKey(chunk.getDimension()), chunkPosition(chunk));
    }

    void onChunkUnload(endstone::ChunkUnloadEvent &event)
    {
        const auto &chunk = event.getChunk();
        chunks_.unload(dimensionKey(chunk.getDimension()), chunkPosition(chunk));
    }

    void onJoin(endstone::PlayerJoinEvent &event)
    {
        const auto &player = event.getPlayer();
        auto &viewer = viewers_[player.getUniqueId()];
        viewer.ready_frame = frame_ + 1;
        viewer.java_request.reset();
        viewer.bedrock_request.reset();
        viewer.head_mask = takeHeadMask(player);
        wear_audience_.addPlayer(player);
        if (!avatar_rejoins_.empty()) {
            const auto id = avatarPlayerId(player);
            if (const auto it = avatar_rejoins_.find(id); it != avatar_rejoins_.end()) {
                viewer.avatar_request = it->second;
                avatar_rejoins_.erase(it);
            }
        }
    }

    void onQuit(endstone::PlayerQuitEvent &event)
    {
        const auto &player = event.getPlayer();
        wear_audience_.forgetPlayer(player);
        if (const auto it = viewers_.find(player.getUniqueId()); it != viewers_.end()) {
            if (const auto &request = it->second.avatar_request) {
                const auto id = avatarPlayerId(player);
                if (request->rejoin && Clock::now() < request->expires && avatar_capture_.arm(id, id)) {
                    auto retry = *request;
                    retry.rejoin = false;
                    avatar_rejoins_.insert_or_assign(id, retry);
                }
                else {
                    avatar_capture_.cancel(id);
                }
            }
            viewers_.erase(it);
        }
    }

    void onDimension(endstone::PlayerDimensionChangeEvent &event)
    {
        resetViewer(event.getPlayer());
    }

    void onRespawn(endstone::PlayerRespawnEvent &event)
    {
        resetViewer(event.getPlayer());
    }

    void resetViewer(const endstone::Player &player)
    {
        wear_audience_.addPlayer(player);
        if (const auto it = viewers_.find(player.getUniqueId()); it != viewers_.end()) {
            it->second.helmet.reset();
            clearAvatar(player, it->second);
            clearView(player, it->second);
            clearWear(player, it->second);
            it->second.dimension.clear();
            it->second.ready_frame = frame_ + 2;
        }
    }

    void refresh()
    {
        ++frame_;
        try {
            if (!avatar_rejoins_.empty()) {
                const auto now = Clock::now();
                std::erase_if(avatar_rejoins_, [&](const auto &entry) {
                    if (entry.second.expires > now) {
                        return false;
                    }
                    avatar_capture_.cancel(entry.first);
                    return true;
                });
            }
            deliverJava();
            deliverBedrock();
            commitPending();
            FrameSkins skins;
            for (auto *player : getServer().getOnlinePlayers()) {
                const auto it = viewers_.find(player->getUniqueId());
                if (it == viewers_.end() || it->second.ready_frame > frame_) {
                    continue;
                }
                const auto version = player->getGameVersion();
                if (protocol::supports(version)) {
                    refreshAvatar(*player, it->second);
                    refreshViewer(*player, it->second, version, skins);
                }
            }
        }
        catch (const std::exception &error) {
            getLogger().error("Could not refresh EnderSkull: {}", error.what());
        }
    }

    void refreshViewer(const endstone::Player &player, Viewer &state, std::string_view version,
                       FrameSkins &skins)
    {
        auto &dimension = player.getDimension();
        auto dimension_id = dimensionKey(dimension);
        if (state.dimension != dimension_id) {
            clearView(player, state);
            state.dimension = std::move(dimension_id);
        }
        const auto location = player.getLocation();
        const Point center{location.getX() - 0.5F, location.getY(), location.getZ() - 0.5F};
        const auto nearby = chunks_.nearby(
            state.dimension, center, kRadius, kMaxVisible,
            [&](ChunkPos chunk) { return store_->loadChunk(state.dimension, chunk); },
            [&](BlockPos pos, const Head &) { return hasHead(dimension, pos); });

        bool large_spawned = false;  // Stagger large model snapshots when a viewer enters range.
        state.view.refresh(
            nearby, next_actor_, frame_,
            [&](ActorId actor, BlockPos pos, const Head &head) -> std::optional<HeadActor> {
                const bool persona = isPersonaKey(head.skin_key);
                const bool model = isModelKey(head.skin_key);
                if ((persona || model) && large_spawned) {
                    return std::nullopt;
                }
                const auto [it, inserted] = skins.try_emplace(head.skin_key);
                auto &skin = it->second;
                if (inserted) {
                    if (model) {
                        skin.model = store_->loadModel(head.skin_key);
                    }
                    else {
                        skin.stored =
                            persona ? store_->loadPersona(head.skin_key) : store_->loadSkin(head.skin_key);
                    }
                }
                if (model) {
                    if (!skin.model) {
                        return std::nullopt;
                    }
                    const auto uuid = randomActorUuid();
                    for (const auto &packet :
                         protocol::spawnModel(uuid, actor, modelPosition(pos, head.facing), head.facing.yaw,
                                              head.skin_key, *skin.model, version)) {
                        send(player, packet);
                    }
                    large_spawned = true;
                    return HeadActor{actor, frame_ + 2, uuid};
                }
                if (!skin.stored || (!persona && textureWidth(skin.stored->size()) == 0)) {
                    return std::nullopt;
                }
                const auto uuid = randomActorUuid();
                if (persona) {
                    const bool animated = !state.head_mask;
                    if (animated && !skin.prepared) {
                        skin.animated = prepareAnimatedPersona(head.skin_key, *skin.stored);
                        skin.prepared = true;
                    }
                    const auto &visual = animated ? skin.animated : skin.stored;
                    if (!visual) {
                        return std::nullopt;
                    }
                    const auto mode = animated ? protocol::PersonaPlacement::Animated
                                               : protocol::PersonaPlacement::Masked;
                    for (const auto &packet : protocol::spawnPlacedPersona(uuid, actor, pos, head.facing, *visual,
                                                                          mode)) {
                        send(player, packet);
                    }
                    large_spawned = true;
                    const auto reveal = frame_ + kPersonaHeadRevealFrames;
                    return HeadActor{actor, reveal, uuid, animated ? reveal + 2 : 0};
                }
                for (const auto &packet : protocol::spawn(uuid, actor, modelPosition(pos, head.facing),
                                                          head.facing.yaw, head.skin_key, *skin.stored, version)) {
                    send(player, packet);
                }
                return HeadActor{actor, frame_ + 1, {}};
            },
            [&](ActorId actor) { send(player, protocol::reveal(actor)); },
            [&](const HeadActor &actor) { removeHeadActor(player, actor); },
            [&](ActorId actor) {
                for (const auto &packet : protocol::animatePersonaHead(actor)) {
                    send(player, packet);
                }
            });
    }

    std::optional<Store> store_;
    std::optional<JavaWorker> java_;
    std::optional<BedrockWorker> bedrock_;
    bool offline_bedrock_ = false;
    std::shared_ptr<endstone::Task> refresh_task_, wear_task_;
    WearAudience wear_audience_;
    std::uint64_t wear_tick_ = 0, wear_revision_ = 0;
    bool had_worn_ = false;
    std::map<PlacementKey, PendingChange> pending_;
    ChunkCache chunks_;
    AvatarCapture avatar_capture_;
    std::map<ActorUuid, AvatarRequest> avatar_rejoins_;
    std::mutex pack_mutex_;
    std::unordered_map<endstone::SocketAddress, Clock::time_point> head_mask_connections_;
    bool avatar_listener_ = false;
    std::unordered_map<endstone::UUID, Viewer> viewers_;
    std::uint64_t frame_ = 0;
    ActorId next_actor_ = kFirstActor;
};

}  // namespace enderskull

ENDSTONE_PLUGIN("enderskull", "0.8.0-equip.1", enderskull::EnderSkullPlugin)
{
    description = "Custom Bedrock and Java player heads";
    command("enderskull")
        .description("生成 Bedrock 或 Java 自定义头颅")
        // Bedrock 2225 resolves overlapping optional overloads too early. Dispatch a single grammar here.
        .usages("/enderskull [mode_or_player: str] [value: str] [player: str]")
        .aliases("ensk")
        .permissions("enderskull.use");
    permission("enderskull.use")
        .description("生成自定义玩家头颅")
        .default_(endstone::PermissionDefault::Operator);
    permission("enderskull.avatar")
        .description("捕获、预览 Bedrock 外观并发放 Persona 头颅")
        .default_(endstone::PermissionDefault::Operator);
}
