#include "protocol/FrameWire.h"

#include <bit>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {

using enderskull::BlockPos;
using namespace enderskull::protocol;

void require(bool condition, std::string_view message)
{
    if (!condition) {
        throw std::runtime_error(std::string(message));
    }
}

std::string raw(std::initializer_list<unsigned> bytes)
{
    std::string result;
    for (const auto byte : bytes) {
        result.push_back(static_cast<char>(byte));
    }
    return result;
}

std::string var(std::uint32_t n)
{
    std::string result;
    while (n >= 128) {
        result.push_back(static_cast<char>((n & 127U) | 128U));
        n >>= 7;
    }
    result.push_back(static_cast<char>(n));
    return result;
}

std::string field(unsigned type, std::string_view name, std::string_view value)
{
    return raw({type}) + var(static_cast<std::uint32_t>(name.size())) + std::string(name) +
           std::string(value);
}

std::string str(std::string_view field_name, std::string_view value)
{
    return field(8, field_name, var(static_cast<std::uint32_t>(value.size())) + std::string(value));
}

std::string floatTag(std::string_view name, float value)
{
    const auto bits = std::bit_cast<std::uint32_t>(value);
    return field(5, name, raw({bits & 255U, (bits >> 8) & 255U, (bits >> 16) & 255U, bits >> 24}));
}

std::string item(std::string_view key, std::string_view name = "minecraft:player_head", unsigned count = 1)
{
    // Historical disk NBT both tag and top-level fields may appear in any order.
    const auto tag = field(10, "tag", str("EnderSkull", key) + raw({0}));
    return field(10, "Item",
                 tag + field(2, "Damage", raw({0, 0})) + str("Name", name) + field(1, "Count", raw({count})) +
                     raw({0}));
}

std::string root(std::string_view entries)
{
    return raw({10, 0}) + std::string(entries) + raw({0});
}

std::string sized(std::string_view bytes)
{
    return var(static_cast<std::uint32_t>(bytes.size())) + std::string(bytes);
}

void testChunkDelivery(const std::string &frame, const std::string &foreign, const std::string &prefix)
{
    // v9 block data with two layers: 3-bit indices padded to full words; single-value secondary layer.
    const auto terrain = raw({9, 2, 252, 7}) + std::string(4 * 410, '\0') + raw({2, 0, 1, 0});
    // Fixed-LE center (-1,-3,17). Entry (-1,-1,+1) lies in subchunk (-2,-4,18).
    const auto center = raw({0xff, 0xff, 0xff, 0xff, 0xfd, 0xff, 0xff, 0xff, 17, 0, 0, 0});
    const auto entry = raw({0xff, 0xff, 1, 1, 1});
    const auto no_heights = raw({0, 0, 0, 0});
    const auto all_air = raw({0, 0, 0, 6, 0}) + no_heights + raw({0});
    std::string heights = raw({1, 1});
    for (int i = 0; i < 16; ++i) {
        heights += raw({16}) + std::string(16, '\0');
    }
    heights += raw({4, 0});
    const auto inline_data = raw({0, 0}) + center + raw({2}) + entry + sized(terrain + foreign + frame) +
                             heights + raw({0}) + all_air;
    const auto inline_chunk = decodeSubChunkFrames(inline_data);
    require(inline_chunk && inline_chunk->dimension == 0 && inline_chunk->updates.size() == 1,
            "decode uncached subchunk with packed block storage, heights and unrelated actor");
    require(inline_chunk->coverage.size() == 2 && inline_chunk->coverage[0].contains({-17, -64, 302}) &&
                !inline_chunk->coverage[0].contains({-17, -48, 302}) &&
                inline_chunk->coverage[1].contains({-16, -48, 272}),
            "successful and all-air subchunks cover only their exact section");
    require(inline_chunk->updates.front().original_payload == prefix + frame &&
                inline_chunk->updates.front().masked_payload ==
                    decodeFrameUpdate(prefix + frame)->masked_payload,
            "subchunk actors are reconstructed as original and masked #56 payloads");

    const auto cached_subchunk = raw({1, 0}) + center + raw({1}) + entry + sized(frame) + no_heights +
                                 raw({1, 0x12, 0x34, 0, 0, 0, 0, 0, 0});
    const auto cached = decodeSubChunkFrames(cached_subchunk);
    require(cached && cached->updates.size() == 1 &&
                cached->updates.front().original_payload == prefix + frame,
            "cached subchunk embeds only concatenated actor roots; blob hash remains untouched");

    require(!decodeSubChunkFrames(inline_data + raw({0})), "reject trailing subchunk envelope bytes");
    require(!decodeSubChunkFrames(raw({0, 0}) + center + raw({1}) + entry + sized(raw({10}) + frame) +
                                  no_heights + raw({0})),
            "do not search past an unsupported subchunk version for NBT marker bytes");
    auto wrong_subchunk = cached_subchunk;
    wrong_subchunk[16] = 0;  // Relative Y changes from -1 to 0.
    require(!decodeSubChunkFrames(wrong_subchunk), "reject actor outside declared subchunk");

    const auto announce = raw({3, 36, 0});  // x=-2, z=18, dimension=0.
    const auto single_biome = raw({1, 0}) + std::string(23, '\xff');
    const auto inline_level = decodeLevelChunkFrames(
        announce + raw({1, 0, 0, 0}) + sized(terrain + single_biome + raw({0}) + foreign + frame) + raw({0}));
    require(inline_level && inline_level->updates.size() == 1 &&
                inline_level->updates.front().original_payload == prefix + frame,
            "decode full chunk after known block, biome and border boundaries");
    require(inline_level->coverage.size() == 1 && inline_level->coverage[0].contains({-17, 319, 302}) &&
                !inline_level->coverage[0].contains({-16, 319, 302}),
            "full LevelChunk covers entire matching column");
    const auto announcement =
        decodeLevelChunkFrames(announce + raw({0, 1, 48, 0, 0}) + sized(single_biome + raw({0})) + raw({1}));
    require(announcement && announcement->updates.empty() && announcement->coverage.empty(),
            "request-mode LevelChunk announces biome data but does not cover any frame positions");
    const auto cached_level = decodeLevelChunkFrames(announce + raw({0, 0, 1, 1}) + std::string(8, '\0') +
                                                     sized(raw({0}) + frame) + raw({0}));
    require(cached_level && cached_level->updates.size() == 1 &&
                cached_level->updates.front().original_payload == prefix + frame,
            "cached LevelChunk tail begins at the border count");
    require(!decodeLevelChunkFrames(announce + raw({0, 0, 1, 0}) + sized(raw({1}) + frame) + raw({0})),
            "fail closed on unsupported border blocks");

    constexpr std::uint32_t kLarge = 2 * 1024 * 1024 + 1;
    const auto oversized_unrelated =
        root(str("id", "Chest") + field(7, "payload", var(2 * kLarge) + std::string(kLarge, 'a')));
    const auto valid_after_large =
        decodeSubChunkFrames(raw({0, 0}) + center + raw({1}) + entry +
                             sized(terrain + oversized_unrelated + frame) + no_heights + raw({0}));
    require(valid_after_large && valid_after_large->updates.size() == 1 &&
                valid_after_large->updates.front().original_payload == prefix + frame,
            "consume valid large unrelated NBT structurally without retaining it or losing later frames");
}

void run()
{
    // x=-17 (33), y=-64 (127), z=302 (604), all zigzag including negative Y.
    const auto prefix = raw({33, 127, 0xdc, 0x04});
    const auto xyz = field(3, "x", raw({33})) + field(3, "y", raw({127})) + field(3, "z", raw({0xdc, 0x04}));
    const auto key = "persona-" + std::string(64, 'b');
    const auto glow = str("id", "GlowItemFrame");
    const auto base = xyz + glow + field(1, "isMovable", raw({1}));
    const auto tails =
        field(9, "futureList", raw({10, 4}) + str("Item", "nested, must stay intact") + raw({0, 0})) +
        field(7, "futureBytes", raw({6, 0, 10, 0})) + field(9, "emptyList", raw({0, 0})) +
        field(11, "futureInts", raw({2, 0x81, 0x02})) +
        field(12, "futureLongs", raw({2, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 1})) +
        str("UTF8", std::string(130, 'y'));
    auto payload = prefix + root(base + item(key) + floatTag("ItemRotation", -45.0F) + tails);
    const auto frame = decodeFrameUpdate(payload);
    require(frame && frame->glow && frame->id() == "GlowItemFrame" &&
                frame->position == BlockPos{-17, -64, 302} && frame->turn == 7 && frame->skin_key == key,
            "decode named glow frame with signed xyz and negative item rotation");
    require(frame->masked_payload == prefix + root(base + floatTag("ItemRotation", -45.0F) + tails),
            "mask removes only root Item, preserving unrelated fields byte-for-byte");
    const auto masked = decodeFrameUpdate(*frame->masked_payload);
    require(masked && !masked->skin_key && !masked->masked_payload && masked->turn == 7,
            "synthetic mask remains a valid empty glow frame retaining rotation");

    const auto foreign = root(xyz + str("id", "Chest") + item(key));
    const auto frame_nbt = root(base + item(key));
    testChunkDelivery(frame_nbt, foreign, prefix);
    const auto block_entities = foreign + frame_nbt + root("");
    const auto first = decodeFrameNbt(block_entities);
    require(first && first->consumed == foreign.size() && !first->update,
            "walk non-frame root in chunk stream");
    const auto second = decodeFrameNbt(std::string_view(block_entities).substr(first->consumed));
    require(second && second->consumed == frame_nbt.size() && second->update &&
                second->update->skin_key == key && second->update->turn == 0 &&
                second->update->masked_payload == root(base),
            "walk next frame root, without copying the rest of a chunk tail");

    const auto normal = str("id", "ItemFrame");
    const auto oversized_head =
        decodeFrameUpdate(prefix + root(normal + item(key) + str("future", std::string(4096, 'w'))));
    require(oversized_head && !oversized_head->skin_key && !oversized_head->masked_payload &&
                oversized_head->original_payload.empty(),
            "cap retained frame payloads and leave oversized heads vanilla");
    for (unsigned step = 0; step < 8; ++step) {
        const auto turned = decodeFrameUpdate(
            prefix + root(normal + item(key) + floatTag("ItemRotation", 45.0F * step + 360.0F)));
        require(turned && !turned->glow && turned->id() == "ItemFrame" && turned->turn == step,
                "all eight turns; fallback to packet positions without duplicated NBT xyz");
    }

    const std::string_view wrong_item = "minecraft:diamond";
    for (const auto &contents :
         {item(key, wrong_item), item(""), item(std::string(129, 'a')), item(key, "minecraft:player_head", 0),
          item(key, "minecraft:player_head", 255), item(std::string("a\0b", 3)), str("EnderSkull", key),
          std::string{}}) {
        const auto not_owned = decodeFrameUpdate(prefix + root(normal + contents));
        require(not_owned && !not_owned->skin_key && !not_owned->masked_payload,
                "leave empty and unrelated items alone");
    }
    require(!decodeFrameUpdate(prefix + foreign), "never interpret another actor as a frame");
    require(!decodeFrameUpdate(frame_nbt), "standalone packet must have a position prefix");
    require(!decodeFrameUpdate(payload + raw({0})), "reject trailing bytes in standalone packet");
    require(!decodeFrameUpdate(raw({32, 127, 0xdc, 4}) + frame_nbt),
            "reject mismatched header position/NBT position");
    require(!decodeFrameUpdate(raw({0xff, 0xff, 0xff, 0xff, 0x1f}) + payload),
            "reject coordinate varint overflow");
    require(!decodeFrameUpdate(prefix + root(glow + normal + item(key))), "reject duplicate actor id");
    require(!decodeFrameUpdate(prefix + root(normal + item(key) + item(key))), "reject duplicate root item");
    require(!decodeFrameUpdate(
                prefix + root(normal + floatTag("ItemRotation", std::numeric_limits<float>::infinity()))),
            "reject non-finite rotation");
    require(!decodeFrameUpdate(prefix + root(normal + field(7, "bad", raw({1})))),
            "reject negative array length");
    require(!decodeFrameUpdate(prefix + root(normal + field(9, "bad", raw({0, 2, 0})))),
            "reject non-empty end list");
    require(!decodeFrameUpdate(prefix + root(normal + field(12, "bad", raw({2}) + std::string(10, '\xff')))),
            "reject oversized long-array varint");
    auto deep = raw({0});
    for (unsigned i = 0; i < 40; ++i) {
        deep = field(10, "more", deep) + raw({0});
    }
    require(!decodeFrameUpdate(prefix + root(normal + field(10, "deep", deep))), "reject excessive nesting");
    require(!decodeFrameUpdate(
                prefix + root(normal + field(7, "large", var(4'194'304) + std::string(2'097'152, 'x')))),
            "bound NBT work and size");
    for (std::size_t n = 0; n < payload.size(); ++n) {
        require(!decodeFrameUpdate(std::string_view(payload).substr(0, n)),
                "every truncated packet must fail closed");
    }

    // Results own both the key and binary strings, not views into Endstone's transient event data.
    payload.clear();
    payload.shrink_to_fit();
    require(frame->skin_key == key &&
                frame->masked_payload == prefix + root(base + floatTag("ItemRotation", -45.0F) + tails),
            "keep masked frame and key alive after packet event returns");
}

}  // namespace

int main()
{
    try {
        run();
    }
    catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
