#pragma once

#include "world/Head.h"

#include <array>
#include <memory>

namespace enderskull {
struct AvatarAppearance;
struct HeadModel;
struct WearPose;
enum class AvatarSkinIds {
    Preview,
    Original
};
enum class AvatarForm {
    Full,
    Head
};
}  // namespace enderskull

namespace enderskull::protocol {

inline constexpr int kVersion = 2225;
inline constexpr std::string_view kGameVersion = "26.60";
inline constexpr std::string_view kSkinEngineVersion = "1.26.60";
inline constexpr ActorId kFirstSyntheticActor = ActorId{1} << 61;

enum class PacketId : int {
    ResourcePackStack = 7,
    AddPlayer = 12,
    RemoveActor = 14,
    MoveActorAbsolute = 18,
    MovePlayer = 19,
    MobArmorEquipment = 32,
    SetActorData = 39,
    SetActorLink = 41,
    ChangeDimension = 61,
    PlayerList = 63,
    PlayerSkin = 93,
    MoveActorDelta = 111,
    AnimateEntity = 158,
};

enum class PersonaPlacement {
    Masked,
    Animated
};

struct Packet {
    PacketId id;
    std::string payload;
};

struct PreparedSpawn {
    std::shared_ptr<const Packet> list;
    Packet add;
};

// Only immutable, already serialized skins can share the large body of a PlayerList entry.
// A retained or in-flight packet is never overwritten, even by a nested send on the same thread.
class SpawnBatch {
    using Skin = std::shared_ptr<const std::string>;

  public:
    [[nodiscard]] PreparedSpawn worn(const ActorUuid &uuid, ActorId actor, const WearPose &pose,
                                     const Skin &skin);
    [[nodiscard]] PreparedSpawn placed(const ActorUuid &uuid, ActorId actor, BlockPos pos, Facing facing,
                                       const Skin &skin, PersonaPlacement mode);
    [[nodiscard]] std::size_t builds() const noexcept
    {
        return mBuilds;
    }

  private:
    [[nodiscard]] std::shared_ptr<const Packet> list(const ActorUuid &uuid, ActorId actor, const Skin &skin);
    struct Slot {
        std::weak_ptr<const std::string> skin;
        std::shared_ptr<Packet> packet;
        std::size_t prefix = 0;
    };
    std::array<Slot, 5> mSlots{};
    std::size_t mNext = 0, mBuilds = 0;
};

struct ActorMotion {
    bool delta = true;
    bool on_ground = false;
    bool teleport = false;
    bool force_move = false;
    bool force_completion = false;
    std::uint64_t interpolation_ticks = 0;
};

[[nodiscard]] bool supports(std::string_view version) noexcept;
[[nodiscard]] bool requiresHeadMaskPack(std::string_view payload);
[[nodiscard]] std::array<Packet, 3> spawn(const ActorUuid &uuid, ActorId actor, Point position, float yaw,
                                          std::string_view skin_key, std::string_view rgba,
                                          std::string_view version);
[[nodiscard]] std::array<Packet, 2> spawnModel(const ActorUuid &uuid, ActorId actor, Point position,
                                               float yaw, std::string_view skin_key, const HeadModel &model,
                                               std::string_view version);
[[nodiscard]] std::array<Packet, 2> spawnAvatar(const ActorUuid &uuid, ActorId actor, Point position,
                                                float yaw, const AvatarAppearance &appearance,
                                                AvatarSkinIds ids = AvatarSkinIds::Preview,
                                                AvatarForm form = AvatarForm::Full);
[[nodiscard]] std::string serializePersonaSkin(const AvatarAppearance &appearance, std::string_view key);
[[nodiscard]] std::optional<std::string> serializeClassicSkin(std::string_view key, std::string_view rgba,
                                                              std::string_view version, bool slim = false);
[[nodiscard]] std::array<Packet, 2> spawnPlacedPersona(const ActorUuid &uuid, ActorId actor, BlockPos pos,
                                                       Facing facing, std::string_view serialized_skin,
                                                       PersonaPlacement mode = PersonaPlacement::Masked);
[[nodiscard]] std::array<Packet, 2> spawnWornPersona(const ActorUuid &uuid, ActorId actor,
                                                     const WearPose &pose, std::string_view serialized_skin,
                                                     float scale = kAnimatedPersonaScale);
[[nodiscard]] Packet moveWornPersona(ActorId actor, const WearPose &pose);
[[nodiscard]] Packet moveActorPreview(ActorId actor, const WearPose &pose, ActorMotion motion);
[[nodiscard]] Packet previewPlayerSeat(ActorId rider, Point seat);
[[nodiscard]] Packet previewLink(ActorId carrier, ActorId rider, bool attached);
[[nodiscard]] Packet previewYaw(ActorId rider, float yaw);
[[nodiscard]] Packet previewMark(ActorId actor, std::int32_t mark);
[[nodiscard]] std::optional<std::uint64_t> addedPlayerRuntimeId(std::string_view payload);
[[nodiscard]] std::optional<std::uint64_t> armorOwnerRuntimeId(std::string_view payload);
[[nodiscard]] std::optional<ActorId> removedActorId(std::string_view payload);
[[nodiscard]] Packet playAnimation(ActorId actor, std::string_view animation, std::string_view controller,
                                   std::string_view stop_expression = "0");
[[nodiscard]] std::array<Packet, 2> animateSmallHead(ActorId actor);
[[nodiscard]] std::array<Packet, 3> animatePersonaHead(ActorId actor);
[[nodiscard]] std::array<Packet, 2> despawnAvatar(const ActorUuid &uuid, ActorId actor);
[[nodiscard]] Packet reveal(ActorId actor);
[[nodiscard]] Packet remove(ActorId actor);

}  // namespace enderskull::protocol
