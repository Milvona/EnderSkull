#include "appearance/Appearance.h"
#include "commands/LookupBatch.h"
#include "display/FrameSelection.h"
#include "display/SceneSafety.h"
#include "lookup/JavaWorker.h"
#include "protocol/Packets.h"
#include "storage/Store.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {

using namespace enderskull;

void check(bool ok, const char *description)
{
    if (!ok) {
        throw std::runtime_error(description);
    }
}

void testLookupBatch()
{
    Store store(":memory:");
    const PrepareHead prepare{store, messages::Language::Chinese};
    const auto skin = captureTexture(std::string(64 * 64 * 4, 'a'), 64, 64, 4).value();
    const JavaKey key{JavaSource::Player, "notch"};
    const JavaKey next{JavaSource::Player, "other"};
    const auto snapshot = std::make_shared<const JavaResult>(JavaSkin{"Notch", skin});
    LookupBatch<JavaWorker> java({{key, snapshot}});
    int saves = 0, grants = 0;
    const auto save = [&](const JavaResult &result) {
        ++saves;
        return prepare(result);
    };
    std::optional<JavaKey> request;
    const auto give = [&](const JavaKey &recipient, const LookupOutcome &outcome) {
        check(!request && recipient == key, "clear the matching waiter before calling out");
        const auto &head = std::get<LookupHead>(outcome);
        check(head.key == skin.key &&
                  prepare.title(head, recipient) == messages::kPlayerHead.get(prepare.language, "Notch"),
              "canonical Java name and persisted token");
        ++grants;
        request = next;
    };
    java.deliver(request, save, give);
    request = next;
    java.deliver(request, save, give);
    check(request == next && !saves && !store.hasSkin(skin.key),
          "abandoned or unrelated lookups must not be saved");
    for (int i = 0; i < 64; ++i) {
        request = key;
        java.deliver(request, save, give);
        check(request == next, "preserve reentrant requests");
    }
    check(saves == 1 && grants == 64 && store.loadClassicSkin(skin.key),
          "one durable snapshot for all recipients");

    LookupBatch<JavaWorker> failed({{key, snapshot}});
    int attempts = 0;
    const auto fail = [&](const JavaResult &) -> LookupOutcome {
        ++attempts;
        throw std::runtime_error("write failed");
    };
    request = key;
    try {
        failed.deliver(request, fail, give);
        check(false, "save failure must reach the boundary");
    }
    catch (const std::runtime_error &error) {
        check(std::string_view(error.what()) == "write failed" && !request, "failed waiter is consumed once");
    }
    request = key;
    bool reported = false;
    failed.deliver(request, fail, [&](const auto &, const LookupOutcome &outcome) {
        reported = std::get<messages::Text>(outcome).english == messages::kCreateFailed.english;
    });
    check(reported && attempts == 1 && !request, "do not repeat failed writes or issue a bad key");

    auto model = std::make_shared<const BedrockResult>(HeadModel{"{}", std::string(kModelRgbaSize, 'b')});
    LookupBatch<BedrockWorker> bedrock({{"alex", model}});
    int models = 0;
    for (const std::string name : {"Alex", "ALEX"}) {
        std::optional<BedrockRequest> pending{{"alex", name}};
        bedrock.deliver(
            pending,
            [&](const BedrockResult &result) {
                ++models;
                return prepare(result);
            },
            [&](const BedrockRequest &recipient, const LookupOutcome &outcome) {
                const auto &head = std::get<LookupHead>(outcome);
                check(store.loadModel(head.key) &&
                          prepare.title(head, recipient) == messages::kPlayerHead.get(prepare.language, name),
                      "the normalized model lookup retains each recipient's original spelling");
            });
        check(!pending, "Bedrock result delivered");
    }
    check(models == 1, "one model save");
    check(std::get<messages::Text>(prepare(JavaResult{JavaError::NoSkin})).english ==
                  messages::kJavaNoSkin.english &&
              std::get<messages::Text>(prepare(BedrockResult{BedrockError::NoModel})).english ==
                  messages::kNoModel.english,
          "keep provider-specific messages");
}

void testFrameSelection()
{
    using frame::Selection;
    Selection selection;
    std::map<BlockPos, std::uint64_t> frames;
    std::vector<BlockPos> previous;
    auto verify = [&](Point feet, std::uint64_t tick) {
        std::vector<BlockPos> expected, left, removed;
        for (const auto &[pos, retry] : frames) {
            if (retry <= tick && Selection::distance(feet, pos) <= 32 * 32) {
                expected.push_back(pos);
            }
        }
        std::ranges::sort(expected, {},
                          [&](BlockPos pos) { return std::pair{Selection::distance(feet, pos), pos}; });
        expected.resize(std::min(expected.size(), Selection::kMaxVisible));
        for (auto pos : previous) {
            if (!std::ranges::any_of(expected, [&](BlockPos candidate) { return pos == candidate; })) {
                left.push_back(pos);
            }
        }
        const auto scanned = selection.update(
            feet, tick,
            [&](const auto &add) {
                for (auto [pos, retry] : frames) {
                    add(pos, retry);
                }
            },
            [&](BlockPos pos) { removed.push_back(pos); });
        check(left == removed && std::ranges::equal(expected, selection.positions()),
              "shortlist and retirements must match a complete exact rank");
        previous = std::move(expected);
        return scanned;
    };

    frames.emplace(BlockPos{32, 0, 0}, 0);
    frames.emplace(BlockPos{-32, 0, 0}, 0);
    frames.emplace(BlockPos{0, 0, 0}, 6);
    const Point center{0.5F, 0.5F, 0.5F};
    verify(center, 1);
    selection.settle();
    check(!selection.needsVisit(2) && selection.needsVisit(5) && verify(center, 2) == 0,
          "settled frames still receive the five-tick verification");
    selection.wake();
    check(selection.needsVisit(3), "terrain remasking wakes a stationary view");
    verify({1.0F, 0.5F, 0.5F}, 3);
    verify({0.0F, 0.5F, 0.5F}, 4);
    verify(center, 5);
    check(verify(center, 6) == 3, "retry a missing skin without requiring movement");
    frames.clear();
    for (int i = 0; i < 128; ++i) {
        frames.emplace(BlockPos{(i % 16 - 8) * 3, i % 3, (i / 16 - 4) * 4}, 0);
    }
    selection.invalidate();
    check(verify(center, 7) == 128, "dirty selection rebuilds");
    check(verify({0, 0, 0}, 8) < 128, "small movements avoid a full pass");
    for (int tick = 9; tick < 1200; ++tick) {
        if (tick % 41 == 0) {
            frames.begin()->second = tick + 3;
            selection.invalidate();
        }
        const float x = (tick % 111 - 55) * 0.25F;
        const float z = (tick % 53 - 26) * 0.375F;
        verify({x, 0.5F, z}, tick);
    }
    verify({120, 0, -120}, 1200);
    // The first full update is invalidated from inside its own read callback.
    selection.invalidate();
    selection.update(
        center, 1201,
        [&](const auto &add) {
            selection.invalidate();
            for (const auto &[pos, retry] : frames) {
                add(pos, retry);
            }
        },
        [](BlockPos) {});
    previous.assign(selection.positions().begin(), selection.positions().end());
    check(verify(center, 1201) == frames.size(), "in-flight invalidation forces a new scan");
    frames.clear();
    selection.invalidate();
    verify(center, 1201);
    check(previous.empty(), "no retained positions after a dimension clear");
    for (int x = 0; x < 129; ++x) {
        frames.emplace(BlockPos{x, 0, 0}, 0);
    }
    selection.invalidate();
    bool bounded = false;
    try {
        verify(center, 1202);
    }
    catch (const std::length_error &) {
        bounded = true;
    }
    frames.erase(BlockPos{128, 0, 0});
    check(bounded && verify(center, 1203) == 128, "aborted builds never publish partial ranks");
}

void testSpawnBatch()
{
    using namespace protocol;
    const WearPose pose{{2, 63, -7}, 10, 90};
    const BlockPos pos{1, 12, 0};
    const Facing facing{12, 1, 0};
    const auto skin = std::make_shared<const std::string>(64 * 64 * 4, 'a');
    ActorUuid uuid{1, 2, 3};
    const auto verify = [&](const PreparedSpawn &prepared, const std::array<Packet, 2> &reference) {
        check(prepared.list->id == reference[0].id && prepared.list->payload == reference[0].payload &&
                  prepared.add.id == reference[1].id && prepared.add.payload == reference[1].payload,
              "batch must match the original codec byte for byte");
    };
    SpawnBatch batch;
    for (int i = 0; i < 64; ++i) {
        uuid[15] = static_cast<std::uint8_t>(i);
        const auto id = kFirstSyntheticActor + i;
        if (i % 3 == 0) {
            verify(batch.worn(uuid, id, pose, skin), spawnWornPersona(uuid, id, pose, *skin));
        }
        else {
            const auto mode = i % 3 == 1 ? PersonaPlacement::Masked : PersonaPlacement::Animated;
            verify(batch.placed(uuid, id, pos, facing, skin, mode),
                   spawnPlacedPersona(uuid, id, pos, facing, *skin, mode));
        }
    }
    check(batch.builds() == 1, "reuse the body, not the actor identity");
    const auto held = batch.worn(uuid, kFirstSyntheticActor, pose, skin);
    auto other = uuid;
    ++other.front();
    verify(batch.worn(other, kFirstSyntheticActor + 1, pose, skin),
           spawnWornPersona(other, kFirstSyntheticActor + 1, pose, *skin));
    verify(held, spawnWornPersona(uuid, kFirstSyntheticActor, pose, *skin));
    check(batch.builds() == 2, "a nested send cannot overwrite the outer packet");
    for (const ActorId id : {0, 1, 63, 64, -1, -256, 100000}) {
        verify(batch.worn(uuid, id, pose, skin), spawnWornPersona(uuid, id, pose, *skin));
    }
    for (int i = 0; i < 8; ++i) {
        const auto large = std::make_shared<const std::string>(300 * 1024, static_cast<char>(i));
        verify(batch.worn(uuid, 9, pose, large), spawnWornPersona(uuid, 9, pose, *large));
    }
    for (const auto size : {std::size_t{0}, kMaxStoredPersona + 1}) {
        bool rejected = false;
        try {
            (void)batch.worn(uuid, 9, pose, std::make_shared<const std::string>(size, 'b'));
        }
        catch (const std::invalid_argument &) {
            rejected = true;
        }
        check(rejected, "reject empty or oversized skin input");
    }
    int sent = 0;
    sendSpawn(uuid, kFirstSyntheticActor, held, [&](const Packet &packet) {
        check(&packet == (sent++ == 0 ? held.list.get() : &held.add), "do not copy a prepared spawn");
    });
    check(sent == 2, "a prepared spawn still sends two packets to each recipient");
}

void testSpawnRollback()
{
    using namespace protocol;
    const ActorUuid uuid{1, 2, 3};
    const auto id = kFirstSyntheticActor;
    const auto normal = spawnWornPersona(uuid, id, {{1, 2, 3}, 10, 20}, "skin");
    const auto legacy = spawn(uuid, id, {1, 2, 3}, 20, "key", std::string(64 * 64 * 4, 'a'), kSkinEngineVersion);
    const auto cleanup = despawnAvatar(uuid, id);
    const auto verify = [&](std::span<const Packet> packets, std::size_t failAt, bool added) {
        std::vector<Packet> sent;
        bool caught = false;
        try {
            sendSpawn(uuid, id, packets, [&](const Packet &packet) {
                sent.push_back(packet);
                if (sent.size() == failAt) {
                    throw std::runtime_error("spawn");
                }
                if (packet.id == PacketId::RemoveActor) {
                    throw std::runtime_error("cleanup");
                }
            });
        }
        catch (const std::runtime_error &error) {
            caught = std::string_view(error.what()) == "spawn";
        }
        check(caught && sent.size() == failAt + 1 + added && sent.back().id == PacketId::PlayerList &&
                  sent.back().payload == cleanup[1].payload &&
                  (!added || sent[failAt].payload == cleanup[0].payload),
              "rollback must unlist even after a failing actor removal, without masking the first error");
    };
    verify(normal, 1, false);
    verify(normal, 2, true);
    verify(legacy, 1, true);
    verify(legacy, 3, true);
    int sent = 0;
    sendSpawn(uuid, id, normal, [&](const Packet &) { ++sent; });
    check(sent == 2, "successful spawn leaves the list alive");
}

}  // namespace

int main(int argc, char **argv)
{
    try {
        const std::string_view mode = argc > 1 ? argv[1] : "";
        if (mode == "frame_selection") {
            testFrameSelection();
        }
        else if (mode == "lookup_batch") {
            testLookupBatch();
        }
        else if (mode == "spawn_batch") {
            testSpawnBatch();
        }
        else if (mode == "spawn_rollback") {
            testSpawnRollback();
        }
        else {
            throw std::invalid_argument("Select a refresh case.");
        }
        return 0;
    }
    catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
