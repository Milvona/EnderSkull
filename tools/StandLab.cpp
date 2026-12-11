#include "appearance/Appearance.h"
#include "commands/Messages.h"
#include "display/StandAnimation.h"
#include "display/StandFit.h"
#include "platform/Crypto.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <charconv>
#include <chrono>
#include <endstone/endstone.hpp>
#include <format>
#include <locale>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <type_traits>
#include <utility>

namespace enderskull::standprobe {
namespace {

using Clock = std::chrono::steady_clock;
constexpr std::string_view kHeadTrack = "animation.ender_dragon.neck_head_movement";
constexpr std::string_view kHeadController = "esk_stand_axes";

template <typename T> std::optional<T> number(std::string_view text)
{
    T result{};
    if constexpr (std::is_floating_point_v<T>) {
        // libc++ 18 has only integer from_chars; parsing remains independent of the server locale.
        std::istringstream input{std::string(text)};
        input.imbue(std::locale::classic());
        return !text.starts_with('+') && (input >> std::noskipws >> result) && input.eof()
                   ? std::optional(result)
                   : std::nullopt;
    }
    else {
        const auto [end, err] = std::from_chars(text.data(), text.data() + text.size(), result);
        return err == std::errc{} && end == text.data() + text.size() ? std::optional(result) : std::nullopt;
    }
}

ActorUuid playerUuid(const endstone::Player &player)
{
    ActorUuid result{};
    std::ranges::copy(player.getUniqueId(), result.begin());
    return result;
}

void send(const endstone::Player &player, const protocol::Packet &packet)
{
    player.sendPacket(static_cast<int>(packet.id), packet.payload);
}

protocol::Packet turnHead(ActorId actor, const FitPose &pose, std::int32_t hurt_ticks)
{
    // Borrow the stock dragon's head channels. Do not forward any expression from an observed packet.
    const auto &angles = pose.channels;
    auto expression = std::format("v.head_rotation_x={:.5f};v.head_rotation_y={:.5f};"
                                  "v.head_rotation_z={:.5f};",
                                  angles[0], angles[1], angles[2]);
    if (hurt_ticks > 0) {
        // Apply the measured vanilla Y rotation before the head frame (R_y * R_head).
        // Damage metadata is a countdown; use the client's frame phase rather than a guessed duration.
        const auto &m = pose.orientation;
        expression =
            std::format("t.a=3*math.sin(120*math.max({0}-q.frame_alpha,0));"
                        "t.c=math.cos(t.a);t.s=math.sin(t.a);"
                        "t.xx=t.c*({1:.7f})+t.s*({2:.7f});"
                        "t.zx=t.c*({2:.7f})-t.s*({1:.7f});"
                        "t.zy=t.c*({3:.7f})-t.s*({4:.7f});"
                        "t.zz=t.c*({5:.7f})-t.s*({6:.7f});"
                        "v.head_rotation_x=math.atan2(t.zy,t.zz);"
                        "v.head_rotation_y=math.atan2(-t.zx,math.sqrt(t.xx*t.xx+({7:.7f})*({7:.7f})));"
                        "v.head_rotation_z=math.atan2({7:.7f},t.xx);",
                        hurt_ticks, m[0][0], m[2][0], m[2][1], m[0][1], m[2][2], m[0][2], m[1][0]);
    }
    expression += "v.head_position_x=0;v.head_position_y=0;v.head_position_z=0;return 0;";
    return protocol::playAnimation(actor, kHeadTrack, kHeadController, expression);
}

enum class FitMode {
    Tick,
    Plain,
    Native,
    Linked,
    Frame
};

constexpr std::string_view kFitModes[]{"tick", "plain", "native", "linked", "frame"};

std::string_view fitModeName(FitMode mode)
{
    return kFitModes[static_cast<std::size_t>(mode)];
}

bool linkedFit(FitMode mode) noexcept
{
    return mode == FitMode::Linked || mode == FitMode::Frame;
}

struct FitPreview {
    endstone::UUID viewer;
    WearActor fake;
    const endstone::Dimension *dimension;
    std::uint64_t runtime;
    std::int64_t unique;
    std::uint64_t born;
    Clock::time_point start;
    FitMode mode;
    WearPose last_pose;
    std::uint64_t motion_sequence;
    std::optional<motion::Vec3> last_angles{};
    std::uint64_t hurt_sequence = 0, hurt_seen = 0;
    std::int32_t last_hurt = 0;
    motion::PoseBlend blend{};
    std::optional<float> seat_y{};
    std::uint64_t move_packets = 0;
    std::uint64_t yaw_packets = 0;
    std::uint64_t pose_packets = 0;
    std::uint64_t pose_updates = 0;
    std::uint64_t inline_updates = 0;
    std::int32_t frame_marker = 0;
};

bool usable(const endstone::SocketAddress &address)
{
    return !address.getHostname().empty() && address.getPort() != 0;
}

void message(const endstone::CommandSender &sender, messages::Text text)
{
    const auto language = messages::fromLocale(sender.getServer().getLanguage().getLocale());
    sender.sendMessage(std::string(text.get(language)));
}

template <typename T> std::string value(const std::optional<T> &field)
{
    return field ? std::format("{}", *field) : "absent";
}

std::string_view poseClip(const std::optional<std::int32_t> &pose)
{
    if (!pose) {
        return "absent";
    }
    const auto *entry = motion::preset(*pose);
    return entry ? entry->animation : "unsupported";
}

std::string_view animationKind(AnimationKind kind)
{
    switch (kind) {
    case AnimationKind::Preset:
        return "preset";
    case AnimationKind::Wiggle:
        return "wiggle";
    case AnimationKind::HeavyCore:
        return "heavy-core";
    case AnimationKind::Other:
        return "other";
    }
    return "other";
}

std::string_view tagName(SkinTag tag)
{
    switch (tag) {
    case SkinTag::Absent:
        return "absent";
    case SkinTag::String:
        return "string";
    case SkinTag::WrongType:
        return "wrong-type";
    case SkinTag::Unreadable:
        return "unreadable";
    }
    return "unreadable";
}

}  // namespace

class StandLab : public endstone::Plugin {
  public:
    void onEnable() override
    {
        if (getServer().getProtocolVersion() != protocol::kVersion) {
            getLogger().warning("StandQA requires protocol {}.", protocol::kVersion);
            return;
        }
        registerEvent(&StandLab::observe, *this, endstone::EventPriority::Monitor, true);
        registerEvent(&StandLab::quit, *this);
        task_ = getServer().getScheduler().runTaskTimer(*this, [this] { flush(); }, 1, 1);
        getLogger().info("StandQA ready: capture is read-only; fit previews are console opt-in.");
    }

    void onDisable() override
    {
        if (task_) {
            task_->cancel();
            task_.reset();
        }
        stopFit();
        const std::scoped_lock lock(mutex_);
        active_.store(false, std::memory_order_relaxed);
        observer_.reset();
        appearances_.clear();
        trace_ = {};
    }

    bool onCommand(endstone::CommandSender &sender, const endstone::Command &,
                   const std::vector<std::string> &parameters) override
    {
        if (!sender.asConsole() || !task_ || parameters.size() != 1) {
            return false;
        }
        // Keep u64 runtime IDs and decimal offsets out of Bedrock's string-token grammar.
        std::istringstream input(parameters.front());
        std::vector<std::string> args;
        for (std::string token; input >> token;) {
            if (args.size() == 3) {
                return false;
            }
            args.push_back(std::move(token));
        }
        if (args.empty()) {
            return false;
        }
        if (args[0] == "fit" && args.size() >= 2) {
            const auto runtime = number<std::uint64_t>(args[1]);
            if (!runtime || !*runtime) {
                return false;
            }
            const auto name = args.size() == 2 ? std::string_view{"tick"} : std::string_view{args[2]};
            const auto mode = std::ranges::find(kFitModes, name);
            if (mode == std::end(kFitModes)) {
                return false;
            }
            beginFit(sender, *runtime, static_cast<FitMode>(mode - kFitModes));
        }
        else if (args[0] == "fit-offset" && args.size() == 3) {
            const auto lift = number<float>(args[1]), heading = number<float>(args[2]);
            if (!lift || !heading || !std::isfinite(*lift) || !std::isfinite(*heading) ||
                std::abs(*lift) > 0.5F || std::abs(*heading) > 180.0F) {
                return false;
            }
            offset_ = {*lift, *heading};
            sender.sendMessage("StandQA fit offset lift={:.4f} yaw={:.2f}", *lift, *heading);
        }
        else if (args[0] == "fit-off" && args.size() == 1) {
            stopFit();
        }
        else if (args[0] == "start" && args.size() == 1) {
            const auto players = getServer().getOnlinePlayers();
            if (players.size() > 1) {
                message(sender,
                        {"Use a single test client for StandQA.", "StandQA 请只连接一台测试客户端。"});
                return true;
            }
            std::optional<endstone::SocketAddress> target;
            if (!players.empty()) {
                auto address = players.front()->getAddress();
                if (usable(address)) {
                    target = std::move(address);
                }
            }
            stopFit();
            {
                const std::scoped_lock lock(mutex_);
                trace_ = {};
                if (observer_ != target) {
                    appearances_.clear();
                }
                observer_ = std::move(target);
                active_.store(true, std::memory_order_relaxed);
            }
            message(sender, {"StandQA armed. Join or re-enter the stand's view to record its initial state.",
                             "StandQA 已开始。进服或重新进入盔甲架可见范围，以采集初始状态。"});
        }
        else if ((args[0] == "status" || args[0] == "stop") && args.size() == 1) {
            if (args[0] == "stop") {
                stopFit();
                const std::scoped_lock lock(mutex_);
                active_.store(false, std::memory_order_relaxed);
                appearances_.clear();
            }
            status(sender);
        }
        else {
            return false;
        }
        return true;
    }

  private:
    void observe(endstone::PacketSendEvent &event)
    {
        const auto kind = static_cast<protocol::PacketId>(event.getPacketId());
        const bool skin = kind == protocol::PacketId::PlayerList || kind == protocol::PacketId::PlayerSkin;
        if (!active_.load(std::memory_order_relaxed) || event.getSubClientId() != 0 ||
            (!skin && !observes(event.getPacketId())) || !usable(event.getAddress())) {
            return;
        }
        std::optional<StandSample> synced;
        {
            const std::scoped_lock lock(mutex_);
            if (!active_.load(std::memory_order_relaxed) || (observer_ && *observer_ != event.getAddress())) {
                return;
            }
            if (!observer_) {
                observer_ = event.getAddress();
            }
            if (!skin) {
                trace_.feed(event.getPacketId(), event.getPayload());
                if (kind == protocol::PacketId::SetActorData && getServer().isPrimaryThread() && fit_ &&
                    fit_->mode == FitMode::Frame && fit_->pose_packets && event.getPlayer() &&
                    event.getPlayer()->getUniqueId() == fit_->viewer &&
                    runtimePrefix(event.getPayload()) == fit_->runtime) {
                    synced = trace_.sample(fit_->runtime);
                }
            }
            else if (const auto rows = readAppearances(kind, event.getPayload())) {
                for (const auto &row : *rows) {
                    if (isPersonaKey(row.skin_id)) {
                        continue;  // This lab and the main plugin can both emit synthetic avatars.
                    }
                    if (row.persona && (appearances_.contains(row.source) || appearances_.size() < 4)) {
                        appearances_.insert_or_assign(
                            row.source, std::make_shared<const AvatarAppearance>(previewAppearance(row)));
                    }
                    else if (!row.persona) {
                        appearances_.erase(row.source);
                    }
                }
            }
        }
        if (synced && synced->unique == fit_->unique && synced->metadata.pose &&
            motion::preset(*synced->metadata.pose)) {
            // Endstone preserves the enclosing packet's buffer; both updates enter the same recipient batch.
            const auto ticks = hurtTicks(*fit_, *synced);
            if (sendFrameMark(*event.getPlayer(), *fit_, *synced->metadata.pose, ticks)) {
                ++fit_->inline_updates;
            }
        }
    }

    void quit(endstone::PlayerQuitEvent &event)
    {
        if (fit_ && fit_->viewer == event.getPlayer().getUniqueId()) {
            fit_.reset();  // The disconnected client already discarded the preview.
        }
        const auto address = event.getPlayer().getAddress();
        const std::scoped_lock lock(mutex_);
        if (observer_ == address) {
            trace_.resetView();
            observer_.reset();
            appearances_.clear();
        }
    }

    void status(const endstone::CommandSender &sender)
    {
        Stats stats;
        bool active, selected;
        {
            const std::scoped_lock lock(mutex_);
            stats = trace_.stats();
            active = active_.load(std::memory_order_relaxed);
            selected = observer_.has_value();
        }
        sender.sendMessage(
            "StandQA active={} observer={} visible={} spawn={} data={} head={} remove={} "
            "seen_pose_ids={}/{} pose_mask=0x{:04x} move_absolute={} move_delta={} "
            "move_unreadable={} hurt_cues={} animation_requests={} other_animations={} dropped={}",
            active, selected, stats.visible, stats.spawns, stats.data, stats.equipment, stats.removals,
            std::popcount(stats.pose_mask), motion::kPoseCount, stats.pose_mask, stats.absolute_moves,
            stats.delta_moves, stats.bad_moves, stats.hurt_cues, stats.animation_requests,
            stats.unknown_animations, stats.dropped);
        if (fit_) {
            sender.sendMessage(
                "StandQA fit mode={} attached={} dummy_moves={} yaw_packets={} pose_packets={} "
                "pose_updates={} inline_updates={}",
                fitModeName(fit_->mode), fit_->seat_y.has_value(), fit_->move_packets, fit_->yaw_packets,
                fit_->pose_packets, fit_->pose_updates, fit_->inline_updates);
        }
    }

    void flush()
    {
        std::vector<Event> records;
        {
            const std::scoped_lock lock(mutex_);
            if (active_.load(std::memory_order_relaxed)) {
                trace_.nextTick();
            }
            records = trace_.take();
        }
        for (const auto &event : records) {
            log(event);
        }
        ++fit_tick_;
        updateFit();
    }

    void beginFit(const endstone::CommandSender &sender, std::uint64_t runtime, FitMode mode)
    {
        const auto players = getServer().getOnlinePlayers();
        if (!active_.load(std::memory_order_relaxed) || players.size() != 1 ||
            !protocol::supports(players.front()->getGameVersion())) {
            message(sender,
                    {"Start StandQA with one 26.60 client first.", "请先开始诊断并连接一台 26.60 客户端。"});
            return;
        }
        const auto &player = *players.front();
        std::optional<StandSample> sample;
        std::shared_ptr<const AvatarAppearance> appearance;
        {
            const std::scoped_lock lock(mutex_);
            if (observer_ == player.getAddress()) {
                sample = trace_.sample(runtime);
                if (const auto it = appearances_.find(playerUuid(player)); it != appearances_.end()) {
                    appearance = it->second;
                }
            }
        }
        const auto *preset =
            sample && sample->metadata.pose ? motion::preset(*sample->metadata.pose) : nullptr;
        const auto pose = preset ? fitPose(*sample, preset->angles, offset_, linkedFit(mode)) : std::nullopt;
        if (!pose || !appearance) {
            sender.sendMessage("StandQA fit missing pose/scale/root or live Persona: runtime={} pose={} "
                               "scale={} root={} persona={}",
                               runtime, sample ? value(sample->metadata.pose) : "absent",
                               sample ? value(sample->metadata.scale) : "absent", sample && sample->root,
                               static_cast<bool>(appearance));
            return;
        }
        const auto key = avatarSkinId(appearance->before_full_id, appearance->after_full_id, true);
        const auto skin = prepareAnimatedPersona(key, protocol::serializePersonaSkin(*appearance, key));
        if (!skin) {
            message(sender, {"Invalid Persona snapshot.", "Persona 快照校验失败。"});
            return;
        }

        stopFit();
        const WearActor fake{randomActorUuid(), next_fake_++};
        fit_ = FitPreview{player.getUniqueId(),
                          fake,
                          &player.getDimension(),
                          runtime,
                          sample->unique,
                          fit_tick_,
                          Clock::now(),
                          mode,
                          pose->actor,
                          sample->motion_sequence};
        for (const auto &packet : protocol::spawnWornPersona(fake.uuid, fake.id, pose->actor, *skin)) {
            send(player, packet);
        }
        getLogger().info("StandQA fit start runtime={} pose={} mode={} actor={} scale={}", runtime,
                         *sample->metadata.pose, fitModeName(mode), fake.id, kAnimatedPersonaScale);
    }

    void stopFit()
    {
        if (!fit_) {
            return;
        }
        if (const auto *player = getServer().getPlayer(fit_->viewer)) {
            if (fit_->seat_y) {
                send(*player, protocol::previewLink(fit_->unique, fit_->fake.id, false));
            }
            for (const auto &packet : protocol::despawnAvatar(fit_->fake.uuid, fit_->fake.id)) {
                send(*player, packet);
            }
        }
        fit_.reset();
        getLogger().info("StandQA fit stopped.");
    }

    void updateFit()
    {
        if (!fit_) {
            return;
        }
        auto &fit = *fit_;
        const auto players = getServer().getOnlinePlayers();
        if (players.size() != 1 || players.front()->getUniqueId() != fit.viewer ||
            &players.front()->getDimension() != fit.dimension) {
            stopFit();
            return;
        }
        const auto &player = *players.front();
        std::optional<StandSample> sample;
        {
            const std::scoped_lock lock(mutex_);
            sample = trace_.sample(fit.runtime);
        }
        const auto seconds = std::chrono::duration<double>(Clock::now() - fit.start).count();
        if (!sample || sample->unique != fit.unique || !sample->metadata.pose ||
            !fit.blend.update(*sample->metadata.pose, seconds)) {
            stopFit();
            return;
        }
        const auto angles = fit.blend.sample(seconds);
        const bool linked = linkedFit(fit.mode);
        const auto pose = angles ? fitPose(*sample, *angles, offset_, linked) : std::nullopt;
        if (!pose) {
            stopFit();
            return;
        }
        if (!linked && wearPoseChanged(fit.last_pose, pose->actor)) {
            if (fit.mode == FitMode::Native) {
                protocol::ActorMotion flags;
                if (sample->motion && sample->motion_sequence != fit.motion_sequence) {
                    const auto &m = *sample->motion;
                    flags = {m.delta,      m.on_ground,        m.teleport,
                             m.force_move, m.force_completion, m.interpolation_ticks.value_or(0)};
                }
                send(player, protocol::moveActorPreview(fit.fake.id, pose->actor, flags));
            }
            else {
                send(player, protocol::moveWornPersona(fit.fake.id, pose->actor));
            }
            fit.last_pose = pose->actor;
            ++fit.move_packets;
        }
        fit.motion_sequence = sample->motion_sequence;
        const auto age = fit_tick_ - fit.born;
        if (age == 20) {
            send(player, protocol::reveal(fit.fake.id));
        }
        if (age == 30) {
            for (const auto &packet : protocol::animatePersonaHead(fit.fake.id)) {
                send(player, packet);
            }
        }
        if (linked && age >= 31) {
            const float seat = kStandSeatHeight + offset_.lift;
            if (fit.seat_y != seat) {
                send(player, protocol::previewPlayerSeat(fit.fake.id, {0, seat, 0}));
                if (!fit.seat_y) {
                    send(player, protocol::previewLink(fit.unique, fit.fake.id, true));
                }
                fit.seat_y = seat;
            }
            if (std::remainder(pose->actor.yaw - fit.last_pose.yaw, 360.0F) != 0.0F) {
                send(player, protocol::previewYaw(fit.fake.id, pose->actor.yaw));
                fit.last_pose.yaw = pose->actor.yaw;
                ++fit.yaw_packets;
            }
        }
        if (age >= 34) {
            const auto ticks = hurtTicks(fit, *sample);
            if (fit.mode == FitMode::Frame) {
                sendFrameMark(player, fit, *sample->metadata.pose, ticks);
                if (age == 34) {
                    static const auto expression = framePoseExpression();
                    send(player,
                         protocol::playAnimation(fit.fake.id, kHeadTrack, kHeadController, expression));
                    ++fit.pose_packets;
                }
            }
            else if (fit.mode != FitMode::Plain &&
                     (pose->channels != fit.last_angles || ticks != fit.last_hurt)) {
                send(player, turnHead(fit.fake.id, *pose, ticks));
                fit.last_angles = pose->channels;
                fit.last_hurt = ticks;
                ++fit.pose_packets;
            }
        }
        if (age == 34) {
            const auto &p = pose->actor.origin;
            getLogger().info("StandQA fit ready runtime={} pivot=({:.4f},{:.4f},{:.4f}) yaw={:.2f} "
                             "head=({:.2f},{:.2f},{:.2f})",
                             fit.runtime, p.x, p.y, p.z, pose->actor.yaw, pose->channels[0],
                             pose->channels[1], pose->channels[2]);
        }
    }

    std::int32_t hurtTicks(FitPreview &fit, const StandSample &sample) const noexcept
    {
        if (sample.hurt_sequence != fit.hurt_sequence) {
            fit.hurt_seen = fit_tick_;
            fit.hurt_sequence = sample.hurt_sequence;
        }
        const auto hurt = (fit.mode == FitMode::Native || fit.mode == FitMode::Frame) && fit.hurt_sequence &&
                                  fit_tick_ - fit.hurt_seen <= 2
                              ? sample.metadata.hurt.value_or(0)
                              : 0;
        return hurt > 0 && hurt <= 20 ? hurt : 0;
    }

    bool sendFrameMark(const endstone::Player &player, FitPreview &fit, int pose, int hurt)
    {
        const auto mark = frameMark(pose, hurt, offset_.heading);
        if (fit.frame_marker == mark) {
            return false;
        }
        fit.frame_marker = mark;
        ++fit.pose_updates;
        send(player, protocol::previewMark(fit.fake.id, mark));
        return true;
    }

    void log(const Event &event)
    {
        auto &logger = getLogger();
        const auto key =
            std::format("StandQA seq={} tick={} unique={} runtime={} pre_spawn={}", event.sequence,
                        event.tick, event.unique, event.runtime, event.before_spawn);
        switch (event.kind) {
        case EventKind::Spawn:
            if (event.root && event.metadata) {
                const auto &r = *event.root;
                logger.info("{} event=spawn wire=ok pose={} clip={} scale={} pos=({:.3f},{:.3f},{:.3f}) "
                            "pitch={:.2f} yaw={:.2f} head_yaw={:.2f} body_yaw={:.2f} hurt={}",
                            key, value(event.metadata->pose), poseClip(event.metadata->pose),
                            value(event.metadata->scale), r.position[0], r.position[1], r.position[2],
                            r.pitch, r.yaw, r.head_yaw, r.body_yaw, value(event.metadata->hurt));
            }
            else {
                logger.info("{} event=spawn wire=unreadable", key);
            }
            break;
        case EventKind::Data:
            if (event.metadata) {
                logger.info("{} event=data wire=ok pose={} clip={} scale={} wire_tick={} hurt={}", key,
                            value(event.metadata->pose), poseClip(event.metadata->pose),
                            value(event.metadata->scale), value(event.wire_tick),
                            value(event.metadata->hurt));
            }
            else {
                logger.info("{} event=data wire=unreadable", key);
            }
            break;
        case EventKind::Head:
            if (event.head) {
                logger.info("{} event=head wire=ok item={} count={} tag={} tag_bytes={}", key,
                            event.head->item_id, event.head->count, tagName(event.head->tag),
                            event.head->tag_bytes);
            }
            else {
                logger.info("{} event=head wire=unreadable", key);
            }
            break;
        case EventKind::Move:
            if (event.motion) {
                const auto &m = *event.motion;
                const auto target = event.root
                                        ? std::format("({:.3f},{:.3f},{:.3f})", event.root->position[0],
                                                      event.root->position[1], event.root->position[2])
                                        : "unknown";
                logger.info("{} event=move wire=ok mode={} pos=({},{},{}) target={} "
                            "pitch={} yaw={} head_yaw={} interpolation_ticks={} "
                            "on_ground={} teleport={} force_move={} force_local={} force_completion={}",
                            key, m.delta ? "delta" : "absolute", value(m.position[0]), value(m.position[1]),
                            value(m.position[2]), target, value(m.pitch), value(m.yaw), value(m.head_yaw),
                            value(m.interpolation_ticks), m.on_ground, m.teleport, m.force_move,
                            m.force_local, m.force_completion);
            }
            else {
                logger.info("{} event=move wire=unreadable", key);
            }
            break;
        case EventKind::Cue:
            logger.info("{} event=hurt-cue code={} data={}", key, event.cue->type, event.cue->data);
            break;
        case EventKind::HitSound: {
            const auto &p = *event.hit_sound;
            logger.info("{} event=stand-hit-sound pos=({:.3f},{:.3f},{:.3f}) data={}", key, p[0], p[1], p[2],
                        event.cue->data);
            break;
        }
        case EventKind::Animation:
            logger.info("{} event=animation-request kind={} pose={} has_stop_expression={}", key,
                        animationKind(event.animation->kind), value(event.animation->pose),
                        event.animation->has_stop_expression);
            break;
        case EventKind::Remove:
            logger.info("{} event=remove", key);
            break;
        case EventKind::Reset:
            logger.info("{} event=scope-reset", key);
            break;
        }
    }

    std::atomic_bool active_{false};
    std::mutex mutex_;
    std::optional<endstone::SocketAddress> observer_;
    Trace trace_;
    std::map<ActorUuid, std::shared_ptr<const AvatarAppearance>> appearances_;
    std::shared_ptr<endstone::Task> task_;
    std::optional<FitPreview> fit_;
    FitOffset offset_{};
    std::uint64_t fit_tick_ = 0;
    ActorId next_fake_ = 0x7000'0000'0000'0000;
};

}  // namespace enderskull::standprobe

ENDSTONE_PLUGIN("enderskull_stand_lab", "0.5.0", enderskull::standprobe::StandLab)
{
    description = "EnderSkull Stand QA";
    command("standqa")
        .description("EnderSkull Stand QA")
        .usages("/standqa <request: message>")
        .permissions("enderskull.standqa");
    permission("enderskull.standqa").default_(endstone::PermissionDefault::Operator);
}
