#include "appearance/Appearance.h"

#include "head_mask_config.h"
#include "platform/Crypto.h"

#include <algorithm>
#include <utility>

namespace enderskull {
namespace {

constexpr std::size_t kMaxPacket = 32 * 1024 * 1024;
constexpr std::size_t kMaxAppearance = 4 * 1024 * 1024;
constexpr std::string_view kPersonaPrefix = "persona-enderskull:avatar:";
constexpr std::size_t kLabelLimit = 2048;
constexpr std::size_t kMaxRequests = 8;
constexpr std::uint32_t kPlayerListLimit = 1000;
constexpr std::uint32_t kAnimationLimit = 32;
constexpr std::uint32_t kPieceLimit = 128;
constexpr std::size_t kMaxArmHints = 256;
// The synthetic actor range starts at positive 2^61; ZigZag doubles those positive IDs.
constexpr std::uint64_t kFirstSyntheticActorWire = std::uint64_t{1} << 62;

class Reader {
  public:
    explicit Reader(std::string_view input) : input_(input)
    {
    }

    [[nodiscard]] bool valid() const
    {
        return valid_;
    }
    [[nodiscard]] std::string_view remaining() const
    {
        return input_;
    }
    void require(bool condition)
    {
        valid_ = valid_ && condition;
    }

    std::string_view take(std::size_t count)
    {
        require(count <= input_.size());
        if (!valid()) {
            return {};
        }
        const auto bytes = input_.substr(0, count);
        input_.remove_prefix(count);
        return bytes;
    }

    std::uint8_t byte()
    {
        const auto value = take(1);
        return value.empty() ? 0 : static_cast<std::uint8_t>(value[0]);
    }

    bool boolean()
    {
        const auto value = byte();
        require(value <= 1);
        return value == 1;
    }

    std::uint32_t varUInt()
    {
        return static_cast<std::uint32_t>(readVar(5, 0x0f));
    }
    std::uint32_t littleU32()
    {
        std::uint32_t value = 0;
        for (unsigned i = 0; i < 4; ++i) {
            value |= static_cast<std::uint32_t>(byte()) << (8U * i);
        }
        return value;
    }

    std::uint64_t actorIdWire()
    {
        return readVar(10, 0x01);
    }

    std::string_view blob(std::size_t limit)
    {
        const auto size = varUInt();
        require(size <= limit);
        return take(size);
    }

    SkinImageView image()
    {
        const auto width = littleU32();
        const auto height = littleU32();
        return {blob(kMaxAppearance), width, height};
    }

    ActorUuid uuid()
    {
        ActorUuid result{};
        const auto bytes = take(result.size());
        if (!bytes.empty()) {
            for (std::size_t i = 0; i < result.size(); ++i) {
                result[i] = static_cast<std::uint8_t>(bytes[i ^ std::size_t{7}]);
            }
        }
        return result;
    }

  private:
    std::uint64_t readVar(unsigned width, std::uint8_t last_mask)
    {
        std::uint64_t value = 0;
        for (unsigned i = 0; i < width && valid(); ++i) {
            const auto part = byte();
            require(i + 1 < width || (part & ~last_mask) == 0);
            value |= static_cast<std::uint64_t>(part & 0x7fU) << (7U * i);
            if ((part & 0x80U) == 0) {
                return value;
            }
        }
        require(false);
        return 0;
    }

    std::string_view input_;
    bool valid_ = true;
};

std::uint32_t readPiece(Reader &in)
{
    in.blob(kLabelLimit);  // Piece ID
    const auto type = in.littleU32();
    in.take(16);  // Pack UUID
    in.boolean();
    in.blob(kLabelLimit);  // Product ID
    return type;
}

AppearanceView readSkin(Reader &in, const ActorUuid &source, bool stored = false)
{
    const auto skin_id = in.blob(kLabelLimit);  // Asset ID, not the PlayerList account ID.
    const auto before_full = in.remaining();
    in.blob(kMaxAppearance);  // Resource patch
    const auto pixels = in.image();
    const auto animations = in.varUInt();
    in.require(animations <= kAnimationLimit);
    for (std::uint32_t i = 0; i < animations && in.valid(); ++i) {
        in.image();
        in.varUInt();  // Animated texture type
        in.take(4);    // Frame count (float LE)
        in.varUInt();  // Animation expression
    }
    in.image();               // Cape
    in.blob(kMaxAppearance);  // Geometry
    in.blob(kLabelLimit);     // Minimum engine version
    in.blob(kMaxAppearance);  // Skin animation data
    in.blob(kLabelLimit);     // Cape asset ID
    const auto between_ids = before_full.substr(0, before_full.size() - in.remaining().size());
    const auto full_id = in.blob(kLabelLimit);
    const auto after_full = in.remaining();
    in.take(5);  // Arm size (byte) + skin color (LE32)
    const auto pieces = in.varUInt();
    in.require(pieces <= kPieceLimit);
    for (std::uint32_t i = 0; i < pieces && in.valid(); ++i) {
        readPiece(in);
    }
    const auto tints = in.varUInt();
    in.require(tints <= kPieceLimit);
    for (std::uint32_t i = 0; i < tints && in.valid(); ++i) {
        in.blob(kLabelLimit);  // Wire key is a string (e.g. "hair"), not the piece enum.
        in.take(16);           // Four LE32 colors
    }
    in.boolean();  // Premium asset
    const auto persona = in.boolean();
    in.boolean();  // Persona cape on classic skin
    const auto tail = after_full.substr(0, after_full.size() - in.remaining().size());
    in.require(between_ids.size() + tail.size() <= kMaxAppearance);
    if (stored) {
        in.require(in.take(kUntrustedAvatarTail.size()) == kUntrustedAvatarTail);
    }
    else {
        in.boolean();          // IsPrimaryUser (do not replay)
        in.boolean();          // OverridesPlayerAppearance (do not replay)
        in.blob(16);           // TrustedSkinFlag (do not forward as trusted)
        in.blob(kLabelLimit);  // Profile hash (do not replay)
    }
    return {source, skin_id, between_ids, full_id, tail, persona, pixels};
}

bool classicImage(std::string_view rgba, std::uint32_t width, std::uint32_t height)
{
    // 64x32 skins are normalized from the legacy wide-only layout; they have no arm ambiguity.
    return (width == 64 || width == 128) && width == height && rgba.size() == 4 * width * height;
}

bool internalSkinId(std::string_view id)
{
    return id.starts_with("enderskull:") || id.starts_with(kPersonaPrefix);
}

}  // namespace

std::optional<std::vector<AppearanceView>> readAppearances(protocol::PacketId id, std::string_view payload)
{
    using protocol::PacketId;
    if ((id != PacketId::PlayerList && id != PacketId::PlayerSkin) || payload.size() > kMaxPacket) {
        return std::nullopt;
    }

    Reader in(payload);
    std::vector<AppearanceView> entries;
    if (id == PacketId::PlayerSkin) {
        const auto source = in.uuid();
        entries.push_back(readSkin(in, source));
        in.blob(kLabelLimit);  // New skin name
        in.blob(kLabelLimit);  // Old skin name
    }
    else {
        const auto count = in.varUInt();
        in.require(count <= kPlayerListLimit);
        for (std::uint32_t i = 0; i < count && in.valid(); ++i) {
            const auto variant = in.varUInt();
            const auto action = in.byte();
            in.require(variant <= 1 && action == 1 - variant);
            const auto source = in.uuid();
            if (variant != 1) {
                continue;
            }
            const auto actor = in.actorIdWire();
            for (unsigned field = 0; field < 4; ++field) {
                in.blob(kLabelLimit);  // Name, XUID, PlayFab ID, platform online ID
            }
            in.take(4);  // Platform
            auto entry = readSkin(in, source);
            entry.synthetic = (actor & 1) == 0 && actor >= kFirstSyntheticActorWire;
            entries.push_back(entry);
            in.take(7);  // Teacher, host, subclient and player-list color
        }
    }
    if (!in.valid() || !in.remaining().empty()) {
        return std::nullopt;
    }
    return entries;
}

bool protocol::requiresHeadMaskPack(std::string_view payload)
{
    Reader in(payload);
    if (!in.boolean()) {
        return false;
    }
    const auto packs = in.varUInt();
    in.require(packs <= 65535);
    bool found = false;
    for (std::uint32_t i = 0; i < packs && in.valid(); ++i) {
        const auto id = in.blob(kLabelLimit);
        const auto version = in.blob(kLabelLimit);
        const auto subpack = in.blob(kLabelLimit);
        found |= id == kHeadMaskPackId && version == kHeadMaskPackVersion && subpack.empty();
    }
    in.blob(kLabelLimit);  // Base game version.
    const auto experiments = in.littleU32();
    in.require(experiments <= 1024);
    for (std::uint32_t i = 0; i < experiments && in.valid(); ++i) {
        in.blob(kLabelLimit);
        in.boolean();
    }
    in.boolean();  // Experiments ever toggled.
    in.byte();  // IncludeEditorPacks (2225) or EditorPackType (2259), not used by the mask.
    return found && in.valid() && in.remaining().empty();
}

AvatarAppearance previewAppearance(const AppearanceView &source)
{
    return {std::string(source.skin_id), std::string(source.before_full_id), std::string(source.full_id),
            std::string(source.after_full_id), source.persona};
}

bool isPersonaKey(std::string_view key) noexcept
{
    return key.starts_with(kPersonaPrefix) && key.size() == kPersonaPrefix.size() + 64;
}

std::string avatarSkinId(std::string_view before, std::string_view after, bool persona)
{
    // The two wire slices are self-delimiting. Preserve the Geyser-style cache ID used by previews.
    std::string visual;
    visual.reserve(before.size() + after.size());
    visual.append(before);
    visual.append(after);
    auto key = std::string(persona ? kPersonaPrefix : "enderskull:avatar:");
    key += sha256(visual);
    return key;
}

namespace {

std::optional<AppearanceView> storedPersona(std::string_view key, std::string_view wire)
{
    if (!isPersonaKey(key) || wire.size() > kMaxStoredPersona) {
        return std::nullopt;
    }
    Reader in(wire);
    const auto skin = readSkin(in, {}, true);
    if (!in.valid() || !in.remaining().empty() || !skin.persona || skin.skin_id != key ||
        skin.full_id != key || avatarSkinId(skin.before_full_id, skin.after_full_id, true) != key) {
        return std::nullopt;
    }
    return skin;
}

}  // namespace

bool validStoredPersona(std::string_view key, std::string_view wire)
{
    return storedPersona(key, wire).has_value();
}

std::optional<std::string> prepareAnimatedPersona(std::string_view key, std::string_view wire)
{
    const auto source = storedPersona(key, wire);
    if (!source) {
        return std::nullopt;
    }

    constexpr std::uint32_t cape = 25;  // Persona::PieceType in protocol 2225.
    Reader in(source->after_full_id);
    const auto flags = in.take(5);  // Arm size and skin color
    const auto pieces = in.varUInt();
    std::uint32_t kept = 0;
    std::string filtered;
    for (std::uint32_t i = 0; i < pieces; ++i) {
        const auto start = in.remaining();
        if (readPiece(in) != cape) {
            filtered.append(start.substr(0, start.size() - in.remaining().size()));
            ++kept;
        }
    }
    if (kept == pieces) {
        return std::string(wire);
    }

    auto appearance = previewAppearance(*source);
    appearance.after_full_id.assign(flags);
    // A Cape was removed, so fewer than 128 pieces remain (one VarUInt byte).
    appearance.after_full_id.push_back(static_cast<char>(kept));
    appearance.after_full_id.append(filtered);
    appearance.after_full_id.append(in.remaining());  // Preserve all tint entries and visual flags.
    const auto id = avatarSkinId(appearance.before_full_id, appearance.after_full_id, true);
    return protocol::serializePersonaSkin(appearance, id);
}

void ClassicArmHints::observe(std::span<const AppearanceView> entries)
{
    for (const auto &entry : entries) {
        if (entry.synthetic || entry.source == ActorUuid{} || internalSkinId(entry.skin_id) ||
            internalSkinId(entry.full_id)) {
            continue;
        }
        const auto &[rgba, width, height] = entry.image;
        // v2225 SerializedSkin puts ArmSize immediately after FullID: Slim=0, Wide=1.
        if (entry.persona || !classicImage(rgba, width, height) || entry.after_full_id.empty() ||
            static_cast<std::uint8_t>(entry.after_full_id.front()) > 1) {
            erase(entry.source);
            continue;
        }
        const std::scoped_lock lock(mutex_);
        if (hints_.size() < kMaxArmHints || hints_.contains(entry.source)) {
            hints_.insert_or_assign(entry.source, Hint{sha256(rgba), entry.after_full_id.front() == '\0'});
        }
    }
}

std::optional<bool> ClassicArmHints::slim(const ActorUuid &source, std::string_view rgba, int width,
                                          int height) const
{
    if (width < 0 || height < 0 ||
        !classicImage(rgba, static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height))) {
        return std::nullopt;
    }
    const std::scoped_lock lock(mutex_);
    const auto hint = hints_.find(source);
    return (hint != hints_.end() && hint->second.digest == sha256(rgba)) ? std::optional(hint->second.slim)
                                                                         : std::nullopt;
}

void ClassicArmHints::erase(const ActorUuid &source)
{
    const std::scoped_lock lock(mutex_);
    hints_.erase(source);
}

void ClassicArmHints::clear()
{
    const std::scoped_lock lock(mutex_);
    hints_.clear();
}

bool AvatarCapture::arm(const ActorUuid &viewer, const ActorUuid &source)
{
    const std::scoped_lock lock(mutex_);
    if (requests_.size() >= kMaxRequests && !requests_.contains(viewer)) {
        return false;
    }
    requests_.insert_or_assign(viewer, Request{source, {}});
    waiting_.store(true, std::memory_order_release);
    return true;
}

void AvatarCapture::observe(std::span<const AppearanceView> entries)
{
    if (!waiting_.load(std::memory_order_acquire)) {
        return;
    }
    const std::scoped_lock lock(mutex_);
    if (!waiting_.load(std::memory_order_relaxed)) {
        return;
    }
    for (const auto &entry : entries) {
        std::shared_ptr<const AvatarAppearance> snapshot;
        for (auto &[viewer, request] : requests_) {
            if (request.source == entry.source && !request.result) {
                if (!snapshot) {
                    snapshot = std::make_shared<const AvatarAppearance>(previewAppearance(entry));
                }
                request.result = snapshot;
            }
        }
    }
    updateWaiting();
}

std::shared_ptr<const AvatarAppearance> AvatarCapture::take(const ActorUuid &viewer)
{
    const std::scoped_lock lock(mutex_);
    const auto it = requests_.find(viewer);
    if (it == requests_.end() || !it->second.result) {
        return {};
    }
    auto result = std::move(it->second.result);
    requests_.erase(it);
    return result;
}

void AvatarCapture::cancel(const ActorUuid &viewer)
{
    const std::scoped_lock lock(mutex_);
    requests_.erase(viewer);
    updateWaiting();
}

void AvatarCapture::clear()
{
    const std::scoped_lock lock(mutex_);
    requests_.clear();
    waiting_.store(false, std::memory_order_release);
}

void AvatarCapture::updateWaiting()
{
    waiting_.store(std::ranges::any_of(requests_, [](const auto &entry) { return !entry.second.result; }),
                   std::memory_order_release);
}

void observeAppearancePacket(protocol::PacketId id, std::string_view payload, ClassicArmHints &hints,
                             AvatarCapture &capture)
{
    if (const auto entries = readAppearances(id, payload); entries && !entries->empty()) {
        hints.observe(*entries);
        capture.observe(*entries);
    }
}

}  // namespace enderskull
