#include "display/AnimatedSkins.h"
#include "display/SceneSafety.h"
#include "display/Wear.h"
#include "storage/Store.h"
#include "world/BlockRound.h"
#include "world/PendingHeads.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>

namespace {

using namespace enderskull;
constexpr std::string_view kWorld = "world:Overworld";
constexpr std::string_view kNether = "world:Nether";

void check(bool condition, std::string_view why)
{
    if (!condition) {
        throw std::runtime_error(std::string(why));
    }
}

void testBlockRound()
{
    const BlockPos pos{7, 60, -8};
    BlockRound cache(2);
    BlockSnapshot world{BlockKind::Head};
    int reads = 0;
    const auto probe = [&](BlockPos p) {
        check(p == pos, "probe receives the requested coordinate");
        ++reads;
        return world;
    };
    const auto at = [&] { return cache.read(kWorld, pos, probe); };
    {
        const auto round = cache.begin();
        check(at().kind == BlockKind::Head && at().kind == BlockKind::Head && reads == 1,
              "two observers share the native result in one round");
        {
            const auto nested = cache.begin();
            check(at().kind == BlockKind::Head && reads == 1, "nested work uses the same round");
        }
        world = {BlockKind::GlowFrame, 2};
        check(cache.read(kNether, pos, probe).frameFace(true) == 2 && reads == 2,
              "same position in another dimension has its own snapshot");
        check(!at().frameFace(true) && reads == 2, "another dimension does not override a cached head");
        cache.invalidate(kWorld, pos);
        check(at().frameFace(true) == 2 && !at().frameFace(false) && reads == 3,
              "frame change is observed; regular and glowing frames are distinct");
        world = {BlockKind::GlowFrame, 5};
        cache.invalidate(kWorld, pos);
        check(at().frameFace(true) == 5 && reads == 4, "a new frame face invalidates the old orientation");
        world = {};
        cache.invalidateAll();
        check(at().kind == BlockKind::Unloaded && !at().frameFace(true) && reads == 5,
              "unloaded observes no frame or head");
    }
    world = {BlockKind::Other};
    check(at().kind == BlockKind::Other && at().kind == BlockKind::Other && reads == 7,
          "queries outside a round bypass memoization");
    {
        const auto round = cache.begin();
        check(at().kind == BlockKind::Other && reads == 8, "previous generation never returns a stale hit");
        cache.invalidate(kWorld, pos);
        check(cache.read(kWorld, pos,
                         [&](BlockPos) {
                             cache.invalidate(kWorld, pos);
                             return BlockSnapshot{BlockKind::Head};
                         })
                      .kind == BlockKind::Unloaded,
              "discard a read invalidated during reentry");
        check(at().kind == BlockKind::Other && reads == 9, "a failed observation did not populate the cache");
    }
    BlockRound bounded(1);
    const auto round = bounded.begin();
    const auto spare = [&] { return bounded.read(kNether, pos, probe); };
    (void)bounded.read(kWorld, pos, probe);
    (void)spare();
    (void)spare();
    check(reads == 12, "excess distinct coordinates are read normally without enlarging the cache");
    check(!BlockSnapshot{BlockKind::Frame, 6}.frameFace(false), "reject a face outside the protocol range");
    BlockRound single;
    const auto direct = single.begin(false);
    (void)single.read(kWorld, pos, probe);
    (void)single.read(kWorld, pos, probe);
    check(reads == 14, "one-observer rounds bypass the cache");
}

void testHeadBatch()
{
    Store store(":memory:");
    const Head saved{"saved", {90.0F, 0, 1}}, missing{"unsaved", {180.0F, 1, 0}};
    store.saveSkin(Texture{saved.skin_key, "existing skin"});
    constexpr BlockPos placed{1, 64, 2}, broken{2, 64, 3}, unloaded{17, 64, 3}, mismatch{4, 64, 5};
    constexpr BlockPos replaces{5, 64, 6}, badFk{6, 64, 7};
    const std::array existing{HeadWrite{kWorld, broken, &saved}, HeadWrite{kWorld, unloaded, &saved},
                              HeadWrite{kWorld, mismatch, &saved}};
    store.writeHeads(existing);
    PendingHeads pending;
    pending.set(std::string(kWorld), placed, true, saved);
    pending.set(std::string(kWorld), broken, false);
    pending.set(std::string(kWorld), unloaded, false);
    pending.set(std::string(kWorld), mismatch, false);
    pending.set(std::string(kWorld), replaces, false);
    pending.set(std::string(kWorld), replaces, true, saved);
    pending.set(std::string(kNether), placed, true, saved);

    using Dirty = std::pair<std::string_view, ChunkPos>;
    std::vector<Dirty> dirty;
    int writes = 0;
    const auto inspect = [&](std::string_view dim, BlockPos pos) {
        if (dim == kWorld && pos == unloaded) {
            return BlockKind::Unloaded;
        }
        return dim == kWorld && pos == broken ? BlockKind::Other : BlockKind::Head;
    };
    const auto write = [&](std::span<const HeadWrite> batch) {
        ++writes;
        store.writeHeads(batch);
    };
    const auto invalidate = [&](std::string_view dimension, ChunkPos chunk) {
        dirty.emplace_back(dimension == kWorld ? kWorld : kNether, chunk);
    };
    pending.flush(inspect, write, invalidate);
    check(writes == 1 && dirty == std::vector<Dirty>{{kNether, {0, 0}}, {kWorld, {0, 0}}},
          "one write and one cache invalidation per confirmed dimension/chunk");
    const auto first = store.loadChunk(kWorld, {0, 0});
    const auto contains = [](const ChunkHeads &rows, BlockPos pos) {
        return std::ranges::any_of(rows, [&](const auto &row) { return row.first == pos; });
    };
    check(first.size() == 3 && !contains(first, broken) && contains(first, placed) &&
              contains(first, mismatch) && contains(first, replaces) &&
              store.loadChunk(kWorld, {1, 0}) == ChunkHeads{{unloaded, saved}} &&
              store.loadChunk(kNether, {0, 0}) == ChunkHeads{{placed, saved}},
          "apply mixed edits, coalesce repeated coordinates, leave unloaded and unconfirmed rows intact");
    check(pending.empty(), "completed batch drains queue");

    const auto inspectRetry = [&](std::string_view, BlockPos pos) {
        return pos == placed ? BlockKind::Other : BlockKind::Head;
    };
    pending.set(std::string(kWorld), placed, false);
    pending.set(std::string(kWorld), badFk, true, missing);
    writes = 0;
    dirty.clear();
    bool failed = false;
    try {
        pending.flush(inspectRetry, write, invalidate);
    }
    catch (const std::runtime_error &) {
        failed = true;
    }
    check(failed && writes == 1 && !pending.empty() && dirty.empty() &&
              store.loadChunk(kWorld, {0, 0}) == first,
          "SQLite rolls back a delete before an FK failure; no cache is invalidated and changes can retry");
    store.saveSkin(Texture{missing.skin_key, "available now"});
    pending.flush(inspectRetry, write, invalidate);
    const auto recovered = store.loadChunk(kWorld, {0, 0});
    check(writes == 2 && pending.empty() && dirty == std::vector<Dirty>{{kWorld, {0, 0}}} &&
              !contains(recovered, placed) && contains(recovered, badFk),
          "retry applies the whole batch and invalidates once after commit");

    pending.set(std::string(kWorld), placed, true, saved);
    pending.flush(
        [&](std::string_view, BlockPos pos) {
            pending.set(std::string(kWorld), pos, false);
            return BlockKind::Head;
        },
        write, invalidate);
    check(writes == 2 && !pending.empty() && !contains(store.loadChunk(kWorld, {0, 0}), placed),
          "a newer change during native inspection defers the batch rather than writing a stale key");
}

void testAnimatedCache()
{
    Store store(":memory:");
    const auto skin = captureTexture(std::string(64 * 64 * 4, '\x61'), 64, 64, 4);
    check(skin.has_value(), "classic fixture");
    store.saveSkin(*skin);
    const auto wire = loadAnimatedSkin(store, skin->key);
    check(wire.has_value(), "verify fixture through real SQLite and serialization");
    int reads = 0;
    const auto load = [&](std::string_view key) {
        ++reads;
        return loadAnimatedSkin(store, key);
    };
    HelmetWear wearer;
    std::uint64_t generation = 0;
    {
        AnimatedSkins round(load, 2, wire->size());
        const auto frame = round.get(skin->key);
        wearer.update(skin->key, generation, [&](std::string_view key) { return round.get(key); });
        check(frame && *frame == *wire && frame == round.get(skin->key) && frame == wearer.visual() &&
                  reads == 1,
              "frame, stand and equipment paths share the same verified wire bytes");
        check(!round.get("missing") && !round.get("missing") && !round.get(std::string(129, 'x')) &&
                  reads == 2,
              "cache absent results in the round; do not read oversized keys");
    }
    check(wearer.visual() && *wearer.visual() == *wire, "the equipped owner's copy survives the round");
    AnimatedSkins small(load, 1, 1);
    const auto first = small.get(skin->key), second = small.get(skin->key);
    check(first && second && *first == *wire && *second == *wire && first != second && reads == 4,
          "the byte budget does not change correctness for an uncached snapshot");
    check(!small.get("missing") && !small.get("another-missing") && !small.get("another-missing") &&
              reads == 7,
          "missing entries also respect the count budget");
}

void testCleanup()
{
    Cleanup cleanup;
    int ran = 0;
    cleanup.attempt([&] {
        ++ran;
        throw std::runtime_error("restore failed");
    });
    cleanup.attempt([&] { ++ran; });  // Remove fake actor independently.
    cleanup.attempt([&] {
        ++ran;
        throw std::runtime_error("remove list entry failed");
    });
    bool reported = false;
    try {
        cleanup.rethrow();
    }
    catch (const std::runtime_error &error) {
        reported = std::string_view(error.what()) == "restore failed";
    }
    check(ran == 3 && reported, "clean up all actions and report the first failure");
    bool sending = false;
    try {
        const SendScope outer(sending);
        {
            const SendScope inner(sending);
            check(sending, "nested send is guarded");
        }
        check(sending, "nested send restores previous flag");
        throw std::runtime_error("send");
    }
    catch (const std::runtime_error &error) {
        check(!sending && std::string_view(error.what()) == "send",
              "packet reentry guard is restored on unwind");
    }
}

}  // namespace

int main(int argc, char **argv)
{
    try {
        const auto test = argc == 2 ? std::string_view(argv[1]) : std::string_view{};
        if (test == "block_round") {
            testBlockRound();
        }
        else if (test == "head_batch") {
            testHeadBatch();
        }
        else if (test == "animated_cache") {
            testAnimatedCache();
        }
        else if (test == "cleanup") {
            testCleanup();
        }
        else {
            throw std::invalid_argument("Select a world/refresh test.");
        }
        return 0;
    }
    catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
