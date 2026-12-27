#include "appearance/Appearance.h"
#include "display/Wear.h"
#include "platform/Crypto.h"
#include "protocol/Packets.h"
#include "world/Head.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <endstone/endstone.hpp>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace enderskull::looklab {
namespace {

using protocol::Packet;
using protocol::PacketId;

constexpr int kSetActorData = 39, kSetActorLink = 41, kAnimateEntity = 158;
constexpr std::string_view kLookClip = "animation.armadillo.look_at_target";
constexpr std::string_view kDragonClip = "animation.ender_dragon.neck_head_movement";

// Each run has at most one pose track. Keeping an axis at zero separates the two channels.
struct Case {
    std::string_view name, pitch, yaw;
    std::string_view clip = kLookClip;
};
constexpr std::array kCases{
    Case{"native", "", ""},
    Case{"zero", "0", "0"},
    Case{"dragon-zero", "0", "0", kDragonClip},
    Case{"yaw-plus", "0", "30"},
    Case{"yaw-minus", "0", "-30"},
    Case{"pitch-plus", "30", "0"},
    Case{"pitch-minus", "-30", "0"},
    Case{"live-pitch", "q.ride_head_x_rotation", "0"},
    Case{"live-pitch-flip", "-q.ride_head_x_rotation", "0"},
    Case{"live-yaw-fake", "0", "math.min_angle(q.ride_head_y_rotation-q.body_y_rotation)"},
    Case{"live-yaw-ride", "0", "math.min_angle(q.ride_head_y_rotation-q.ride_body_y_rotation)"},
    Case{"live-both-fake", "q.ride_head_x_rotation",
         "math.min_angle(q.ride_head_y_rotation-q.body_y_rotation)"},
    Case{"live-both-ride", "q.ride_head_x_rotation",
         "math.min_angle(q.ride_head_y_rotation-q.ride_body_y_rotation)"},
};

struct Wire {
    std::string bytes;
    void byte(std::uint8_t b)
    {
        bytes.push_back(std::bit_cast<char>(b));
    }
    void uintVar(std::uint64_t v)
    {
        while (v >= 128) {
            byte(static_cast<std::uint8_t>((v & 127) | 128));
            v >>= 7;
        }
        byte(static_cast<std::uint8_t>(v));
    }
    void intVar(std::int64_t v)
    {
        uintVar((static_cast<std::uint64_t>(v) << 1) ^ (v < 0 ? ~std::uint64_t{0} : 0));
    }
    void le32(std::uint32_t v)
    {
        for (int i = 0; i < 4; ++i, v >>= 8) {
            byte(static_cast<std::uint8_t>(v));
        }
    }
    void real(float v)
    {
        le32(std::bit_cast<std::uint32_t>(v));
    }
    void text(std::string_view s)
    {
        uintVar(s.size());
        bytes.append(s);
    }
    void field(unsigned index, std::uint8_t format)
    {
        uintVar(index);
        uintVar(format);
        byte(format);
    }
};

ActorUuid wireUuid(const endstone::Player &p)
{
    ActorUuid id{};
    std::ranges::copy(p.getUniqueId(), id.begin());
    return id;
}

void send(const endstone::Player &p, const Packet &packet)
{
    p.sendPacket(static_cast<int>(packet.id), packet.payload);
}

void setSeat(const endstone::Player &p, ActorId fake, bool shoulder)
{
    Wire w;
    w.uintVar(static_cast<std::uint64_t>(fake));
    w.uintVar(5);
    w.field(56, 8);  // 2225 seat Vec3, confirmed in Seat Lab on this client.
    w.real(shoulder ? 0.72F : 0.0F);
    w.real(shoulder ? 1.45F : 1.52F);
    w.real(0.0F);
    w.field(57, 0);  // Keep the confirmed seat rotation settings constant between runs.
    w.byte(1);
    w.field(58, 3);
    w.real(0.0F);
    w.field(59, 0);
    w.byte(0);
    w.field(60, 3);
    w.real(0.0F);
    w.bytes.append(3, '\0');
    p.sendPacket(kSetActorData, w.bytes);
}

void link(const endstone::Player &p, ActorId carrier, ActorId fake, bool attached)
{
    Wire w;
    w.intVar(carrier);  // Unique IDs, not runtime IDs.
    w.intVar(fake);
    w.byte(attached ? 2 : 0);  // Passenger / None (the real player is never the rider).
    w.byte(0);
    w.byte(0);
    w.real(0.0F);
    p.sendPacket(kSetActorLink, w.bytes);
}

void playLook(const endstone::Player &p, ActorId fake, const Case &pose)
{
    std::string expr;
    if (pose.clip == kDragonClip) {
        // Diagnostic only: the dragon track also overwrites position (zero is not a no-op).
        expr = "v.head_rotation_x=0;v.head_rotation_y=0;v.head_rotation_z=0;"
               "v.head_position_x=0;v.head_position_y=0;v.head_position_z=0;return 0;";
    }
    else {
        // The 26.60 armadillo track writes only head rotation, in entity coordinates.
        expr = "v.x_head_rotation=";
        expr.append(pose.pitch).append(";v.y_head_rotation=").append(pose.yaw).append(";return 0;");
    }
    Wire w;
    w.text(pose.clip);
    w.text("default");
    w.text(expr);
    w.le32(13);
    w.text("esk_head_axes");
    w.real(0.0F);
    w.uintVar(1);
    w.uintVar(static_cast<std::uint64_t>(fake));
    p.sendPacket(kAnimateEntity, w.bytes);
}

std::uint64_t runtimePrefix(std::string_view bytes)
{
    std::uint64_t v = 0;
    unsigned bit = 0;
    for (const unsigned char b : bytes) {
        if (bit > 63 || (bit == 63 && b > 1)) {
            break;
        }
        v |= static_cast<std::uint64_t>(b & 127) << bit;
        if (!(b & 128)) {
            return v;
        }
        bit += 7;
    }
    return 0;
}

struct Trial {
    endstone::UUID viewer;
    const endstone::Dimension *dimension;
    WearActor fake;
    ActorId carrier;
    const Case *pose;
    std::uint64_t born;
    bool shoulder, attached = false, ready = false;
    unsigned tracks = 0;
};

}  // namespace

class LookLab : public endstone::Plugin {
  public:
    void onEnable() override
    {
        if (!protocol::supportsProtocol(getServer().getProtocolVersion())) {
            return;
        }
        registerEvent(&LookLab::observe, *this, endstone::EventPriority::Monitor, true);
        registerEvent(&LookLab::quit, *this);
        registerEvent(&LookLab::respawn, *this);
        task_ = getServer().getScheduler().runTaskTimer(*this, [this] { tick(); }, 1, 1);
        getLogger().info(
            "Look QA: 2225/2259, one vanilla client, console only, no wearer writes or dummy Move packets.");
    }

    void onDisable() override
    {
        if (task_) {
            task_->cancel();
        }
        if (trial_) {
            if (const auto *p = getServer().getPlayer(trial_->viewer)) {
                clear(*p);
            }
        }
    }

    bool onCommand(endstone::CommandSender &sender, const endstone::Command &,
                   const std::vector<std::string> &args) override
    {
        if (!sender.asConsole() || !task_ || args.empty() || args.size() > 3) {
            return false;
        }
        const auto clients = getServer().getOnlinePlayers();
        if (clients.size() != 1 || !protocol::supportsProtocol(getServer().getProtocolVersion())) {
            sender.sendErrorMessage("Look QA requires exactly one connected client.");
            return true;
        }
        const auto &p = *clients.front();
        if (args[0] == "off" && args.size() == 1) {
            clear(p);
        }
        else if (args[0] == "mark" && args.size() == 2) {
            const auto l = p.getLocation();
            const auto *r = trial_ ? &*trial_ : nullptr;
            getLogger().info(
                "Look QA mark={} case={} ready={} pose_packets={} link_packets={} dummy_moves={} "
                "wearer=({:.3f},{:.3f},{:.3f}) look=({:.1f},{:.1f})",
                args[1], r ? r->pose->name : "off", r && r->ready, r ? r->tracks : 0,
                r && r->attached ? 1 : 0, moves_.load(), l.getX(), l.getY(), l.getZ(), l.getYaw(),
                l.getPitch());
        }
        else if (args[0] == "run" && args.size() >= 2) {
            const auto selected = std::ranges::find(kCases, std::string_view{args[1]}, &Case::name);
            const std::string_view anchor = args.size() == 3 ? std::string_view{args[2]} : "shoulder";
            if (selected == kCases.end() || (anchor != "shoulder" && anchor != "center")) {
                return false;
            }
            begin(sender, p, *selected, anchor == "shoulder");
        }
        else {
            return false;
        }
        return true;
    }

  private:
    void begin(endstone::CommandSender &sender, const endstone::Player &p, const Case &pose, bool shoulder)
    {
        const auto l = p.getLocation();
        auto origin = wearPose({l.getX(), l.getY(), l.getZ()}, l.getPitch(), l.getYaw());
        std::shared_ptr<const AvatarAppearance> appearance;
        {
            const std::scoped_lock lock(skins_mutex_);
            if (const auto it = skins_.find(wireUuid(p)); it != skins_.end()) {
                appearance = it->second;
            }
        }
        if (!appearance || !appearance->persona || !origin) {
            sender.sendErrorMessage("Look QA requires the live Persona of this same player.");
            return;
        }
        const auto key = avatarSkinId(appearance->before_full_id, appearance->after_full_id, true);
        const auto skin = prepareAnimatedPersona(key, protocol::serializePersonaSkin(*appearance, key));
        if (!skin) {
            sender.sendErrorMessage("Look QA Persona snapshot failed validation.");
            return;
        }
        clear(p);
        const WearActor actor{randomActorUuid(), next_++};
        trial_ = Trial{p.getUniqueId(), &p.getDimension(), actor, p.getId(), &pose, tick_, shoulder};
        moves_ = 0;
        observed_ = static_cast<std::uint64_t>(actor.id);
        for (const auto &packet : protocol::spawnWornPersona(actor.uuid, actor.id, *origin, *skin)) {
            send(p, packet);
        }
        getLogger().info("Look QA spawn={} anchor={} actor={} scale={}", pose.name,
                         shoulder ? "shoulder" : "center", actor.id, kAnimatedPersonaScale);
    }

    void clear(const endstone::Player &p)
    {
        if (trial_ && trial_->viewer == p.getUniqueId()) {
            const auto &r = *trial_;
            if (r.attached) {
                link(p, r.carrier, r.fake.id, false);
            }
            for (const auto &packet : protocol::despawnAvatar(r.fake.uuid, r.fake.id)) {
                send(p, packet);
            }
            getLogger().info("Look QA clear={} dummy_moves={}", r.pose->name, moves_.load());
            trial_.reset();
            observed_ = 0;
        }
    }

    void quit(endstone::PlayerQuitEvent &e)
    {
        if (trial_ && trial_->viewer == e.getPlayer().getUniqueId()) {
            trial_.reset();
            observed_ = 0;
        }
        const std::scoped_lock lock(skins_mutex_);
        skins_.erase(wireUuid(e.getPlayer()));
    }
    void respawn(endstone::PlayerRespawnEvent &e)
    {
        clear(e.getPlayer());
    }

    void tick()
    {
        ++tick_;
        if (!trial_) {
            return;
        }
        auto &r = *trial_;
        const auto *p = getServer().getPlayer(r.viewer);
        if (!p) {
            trial_.reset();
            observed_ = 0;
            return;
        }
        if (&p->getDimension() != r.dimension) {
            clear(*p);
            return;
        }
        const auto age = tick_ - r.born;
        if (age == 20) {
            send(*p, protocol::reveal(r.fake.id));
        }
        else if (age == 30) {
            for (const auto &clip : protocol::animatePersonaHead(r.fake.id)) {
                send(*p, clip);
            }
        }
        else if (age == 34) {
            setSeat(*p, r.fake.id, r.shoulder);
            link(*p, r.carrier, r.fake.id, true);
            r.attached = true;
        }
        else if (age == 44) {
            if (!r.pose->pitch.empty()) {
                playLook(*p, r.fake.id, *r.pose);
                ++r.tracks;
            }
            r.ready = true;
            getLogger().info("Look QA ready={} fake={} link_packets=1 scale_packets=3 pose_packets={} "
                             "dummy_moves={} clip={}",
                             r.pose->name, r.fake.id, r.tracks, moves_.load(),
                             r.tracks ? r.pose->clip : "none");
        }
    }

    void observe(endstone::PacketSendEvent &e)
    {
        const int id = e.getPacketId();
        if (id == 18 || id == 19 || id == 111) {
            if (const auto fake = observed_.load(); fake && runtimePrefix(e.getPayload()) == fake) {
                ++moves_;
            }
            return;
        }
        const auto kind = static_cast<PacketId>(id);
        if (kind != PacketId::PlayerList && kind != PacketId::PlayerSkin) {
            return;
        }
        if (const auto rows = readAppearances(kind, e.getPayload())) {
            const std::scoped_lock lock(skins_mutex_);
            for (const auto &row : *rows) {
                if (skins_.contains(row.source) || skins_.size() < 16) {
                    skins_.insert_or_assign(row.source,
                                            std::make_shared<const AvatarAppearance>(previewAppearance(row)));
                }
            }
        }
    }

    std::shared_ptr<endstone::Task> task_;
    std::map<ActorUuid, std::shared_ptr<const AvatarAppearance>> skins_;
    std::mutex skins_mutex_;
    std::optional<Trial> trial_;
    std::atomic<std::uint64_t> observed_{0}, moves_{0};
    ActorId next_ = ActorId{1} << 62;
    std::uint64_t tick_ = 0;
};

}  // namespace enderskull::looklab

ENDSTONE_PLUGIN("enderskull_look_lab", "0.1.0", enderskull::looklab::LookLab)
{
    description = "Isolated Persona head-axis qualification lab";
    command("lookqa").usages("/lookqa [mode: str] [case: str] [anchor: str]");
}
