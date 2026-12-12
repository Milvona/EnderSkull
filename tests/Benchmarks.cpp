#include "commands/LookupBatch.h"
#include "display/AnimatedSkins.h"
#include "display/FrameSelection.h"
#include "display/Wear.h"
#include "lookup/JavaWorker.h"
#include "platform/Crypto.h"
#include "protocol/Packets.h"
#include "storage/Store.h"
#include "world/BlockRound.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <functional>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <type_traits>

namespace {

using namespace enderskull;
using Clock = std::chrono::steady_clock;
constexpr std::string_view kWorld = "world:Overworld";
constexpr int kTrials = 5;

struct Sample {
    std::size_t calls;
    std::size_t result;
    double ms;
};

class TempDatabase {
  public:
    TempDatabase()
    {
        const auto uuid = randomActorUuid();
        const std::string_view bytes(reinterpret_cast<const char *>(uuid.data()), uuid.size());
        path = std::filesystem::temp_directory_path() / ("enderskull-bench-" + sha256(bytes) + ".sqlite3");
        if (std::filesystem::exists(path)) {
            throw std::runtime_error("temporary database path already exists");
        }
    }

    TempDatabase(const TempDatabase &) = delete;
    TempDatabase &operator=(const TempDatabase &) = delete;
    ~TempDatabase()
    {
        std::error_code error;
        std::filesystem::remove(path, error);
    }

    std::filesystem::path path;
};

template <typename Run> void compare(std::string_view name, const Run &run)
{
    std::array<Sample, kTrials> baseline{}, changed{};
    for (int i = 0; i < kTrials; ++i) {
        if (i % 2 == 0) {
            baseline[i] = run(false);
            changed[i] = run(true);
        }
        else {
            changed[i] = run(true);
            baseline[i] = run(false);
        }
        if (baseline[i].result == 0 || baseline[i].result != changed[i].result) {
            throw std::runtime_error("benchmark produced different results");
        }
    }
    const auto median = [](auto &series) {
        std::ranges::sort(series, {}, &Sample::ms);
        return series[kTrials / 2];
    };
    const auto before = median(baseline), after = median(changed);
    std::cout << name << ": " << before.calls << " -> " << after.calls << " calls; " << before.ms << " -> "
              << after.ms << " ms (median of " << kTrials << ")\n";
}

Sample blocks(bool shared)
{
    constexpr int kObservers = 64, kPositions = 32, kRounds = 100;
    std::array<BlockPos, kPositions> positions{};
    std::map<BlockPos, BlockSnapshot> world;
    for (int i = 0; i < kPositions; ++i) {
        positions[i] = {i * 3 - 43, 70 + i % 3, i % 10};
        world.emplace(positions[i], BlockSnapshot{i % 2 ? BlockKind::Head : BlockKind::Frame, i % 6});
    }
    std::size_t reads = 0, signature = 0;
    const auto probe = [&](BlockPos pos) {
        ++reads;
        return world.at(pos);  // Model a native world call; this is not an Endstone measurement.
    };
    BlockRound cache;
    const auto start = Clock::now();
    for (int tick = 0; tick < kRounds; ++tick) {
        const auto round = cache.begin();
        for (int viewer = 0; viewer < kObservers; ++viewer) {
            for (const auto pos : positions) {
                const auto value = shared ? cache.read(kWorld, pos, probe) : probe(pos);
                signature += (value.kind == BlockKind::Head ? 10 : 1) + value.frameFace(false).value_or(0);
            }
        }
    }
    return {reads, signature, std::chrono::duration<double, std::milli>(Clock::now() - start).count()};
}

Sample skins(bool shared)
{
    constexpr int kKeys = 4, kObservers = 64, kRounds = 10;
    Store store(":memory:");
    std::array<std::string, kKeys> keys;
    for (int i = 0; i < kKeys; ++i) {
        const auto skin = captureTexture(std::string(64 * 64 * 4, static_cast<char>(i + 1)), 64, 64, 4);
        if (!skin) {
            throw std::runtime_error("could not create a benchmark skin");
        }
        store.saveSkin(*skin);
        keys[i] = skin->key;
    }
    std::size_t reads = 0, bytes = 0;
    const auto load = [&](std::string_view key) {
        ++reads;
        return loadAnimatedSkin(store, key);
    };
    const auto start = Clock::now();
    for (int tick = 0; tick < kRounds; ++tick) {
        AnimatedSkins cache(load);
        for (int viewer = 0; viewer < kObservers; ++viewer) {
            for (const auto &key : keys) {
                if (shared) {
                    bytes += cache.get(key)->size();
                }
                else {
                    bytes += load(key)->size();
                }
            }
        }
    }
    return {reads, bytes, std::chrono::duration<double, std::milli>(Clock::now() - start).count()};
}

Sample frameRanks(bool indexed, bool moving)
{
    using frame::Selection;
    std::map<BlockPos, std::uint64_t> frames;
    for (int i = 0; i < 128; ++i) {
        frames.emplace(BlockPos{(i % 16 - 8) * 3, i % 3, (i / 16 - 4) * 4}, 0);
    }
    std::array<Selection, 64> observers;
    std::size_t distances = 0, digest = 1;
    const auto record = [&](BlockPos pos) {
        digest = digest * 31 + static_cast<std::size_t>(pos.x * 10000 + pos.y * 100 + pos.z);
    };
    const auto start = Clock::now();
    for (int tick = 0; tick < 100; ++tick) {
        for (std::size_t i = 0; i < observers.size(); ++i) {
            const Point feet{moving ? (tick - 50) * 0.125F : 0.5F, 0.5F, (static_cast<int>(i) - 32) * 0.25F};
            if (indexed) {
                distances += observers[i].update(
                    feet, tick,
                    [&](const auto &add) {
                        for (const auto &[pos, retry] : frames) {
                            add(pos, retry);
                        }
                    },
                    [](BlockPos) {});
                for (const auto pos : observers[i].positions()) {
                    record(pos);
                }
            }
            else {
                // Original per-observer rank. Neither branch includes world reads or client packets.
                std::array<std::pair<float, BlockPos>, Selection::kMaxFrames> nearby;
                std::size_t count = 0;
                for (const auto &[pos, _] : frames) {
                    ++distances;
                    const auto d = Selection::distance(feet, pos);
                    if (d <= 32 * 32) {
                        nearby[count++] = {d, pos};
                    }
                }
                const auto visible = std::min(count, Selection::kMaxVisible);
                std::ranges::partial_sort(nearby.begin(), nearby.begin() + visible, nearby.begin() + count);
                for (std::size_t n = 0; n < visible; ++n) {
                    record(nearby[n].second);
                }
            }
        }
    }
    return {distances, digest, std::chrono::duration<double, std::milli>(Clock::now() - start).count()};
}

template <typename Worker> Sample lookups(bool shared, const typename Worker::Completion &completion)
{
    Store store(":memory:");
    const PrepareHead prepare{store, messages::Language::English};
    std::size_t saves = 0, digest = 0;
    const auto save = [&](const auto &result) {
        ++saves;
        return prepare(result);
    };
    const auto receive = [&](const auto &request, const LookupOutcome &outcome) {
        const auto &head = std::get<LookupHead>(outcome);
        digest +=
            std::hash<std::string>{}(head.key) ^ std::hash<std::string_view>{}(prepare.title(head, request));
    };
    const auto start = Clock::now();
    for (int tick = 0; tick < 10; ++tick) {
        LookupBatch<Worker> batch({completion});
        for (int i = 0; i < 64; ++i) {
            auto request = [&] {
                if constexpr (std::is_same_v<Worker, JavaWorker>) {
                    return std::optional{completion.key};
                }
                else {
                    return std::optional{BedrockRequest{completion.key, i % 2 ? "alex" : "Alex"}};
                }
            }();
            if (shared) {
                batch.deliver(request, save, receive);
            }
            else {
                receive(*request, save(*completion.result));
            }
        }
    }
    return {saves, digest, std::chrono::duration<double, std::milli>(Clock::now() - start).count()};
}

Sample wearerSelection(bool fixed)
{
    constexpr std::array<std::uint64_t, 8> owners{7, 1, 4, 6, 5, 3, 8, 2};
    const WearTarget source{1, {{0, 64, -1}, 15, 90}, std::make_shared<const std::string>("wire")};
    std::size_t nodes = 0, digest = 0;
    const auto start = Clock::now();
    for (int tick = 0; tick < 100; ++tick) {
        for (int viewer = 0; viewer < 64; ++viewer) {
            if (fixed) {
                WearTargets targets;
                for (auto id : owners) {
                    targets.add(id, source);
                }
                for (auto id : owners) {
                    digest += targets.find(id)->revision;
                }
                digest += targets.entries().front().first;
            }
            else {
                struct Previous {
                    std::uint64_t revision;
                    WearPose pose;
                    std::string_view skin;
                };
                std::map<std::uint64_t, Previous> targets;
                for (auto id : owners) {
                    targets.emplace(id, Previous{source.revision, source.pose, *source.skin});
                }
                nodes += targets.size();
                for (auto id : owners) {
                    digest += targets.at(id).revision;
                }
                digest += targets.begin()->first;
            }
        }
    }
    return {nodes, digest, std::chrono::duration<double, std::milli>(Clock::now() - start).count()};
}

Sample spawnLists(bool shared)
{
    using namespace protocol;
    constexpr int kRounds = 100, kObservers = 64;
    const WearPose pose{{0, 64, -1}, 15, 90};
    const auto classic = captureTexture(std::string(128 * 128 * 4, 'a'), 128, 128, 4).value();
    const auto skin = std::make_shared<const std::string>(
        serializeClassicSkin(classic.key, classic.classic->rgba, kSkinEngineVersion).value());
    std::size_t builds = 0, digest = 0;
    const auto consume = [&](const Packet &list, const Packet &add) {
        digest += std::hash<std::string_view>{}(std::string_view(list.payload).substr(0, 32)) ^
                  list.payload.size() ^ std::hash<std::string>{}(add.payload);
    };
    const auto start = Clock::now();
    for (int tick = 0; tick < kRounds; ++tick) {
        SpawnBatch batch;
        for (int viewer = 0; viewer < kObservers; ++viewer) {
            ActorUuid uuid{static_cast<std::uint8_t>(viewer), static_cast<std::uint8_t>(tick)};
            const auto actor = kFirstSyntheticActor + tick * kObservers + viewer;
            if (shared) {
                const auto spawn = batch.worn(uuid, actor, pose, skin);
                consume(*spawn.list, spawn.add);
            }
            else {
                const auto packets = spawnWornPersona(uuid, actor, pose, *skin);
                consume(packets[0], packets[1]);
                ++builds;
            }
        }
        builds += batch.builds();
    }
    return {builds, digest, std::chrono::duration<double, std::milli>(Clock::now() - start).count()};
}

Sample writes(bool batch)
{
    constexpr int kChanges = 128;
    TempDatabase temp;
    Store store(temp.path);
    const Head head{"fixture", {90.0F, 1, 0}};
    store.saveSkin(Texture{head.skin_key, "test"});
    std::array<HeadWrite, kChanges> changes;
    std::vector<HeadWrite> initial;
    for (int i = 0; i < kChanges; ++i) {
        changes[i] = {kWorld, {0, 60 + i, 0}, i % 2 ? &head : nullptr};
        if (!changes[i].head) {
            initial.push_back({kWorld, changes[i].position, &head});
        }
    }
    store.writeHeads(initial);
    const auto start = Clock::now();
    if (batch) {
        store.writeHeads(changes);
    }
    else {
        for (const auto &change : changes) {
            store.writeHeads({&change, 1});
        }
    }
    const auto elapsed = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    const auto rows = store.loadChunk(kWorld, {0, 0});
    if (rows.size() != kChanges / 2 || !std::ranges::all_of(rows, [&](const auto &row) {
            return row.first.y % 2 != 0 && row.second == head;
        })) {
        throw std::runtime_error("batch writes did not produce the requested additions and deletions");
    }
    return {batch ? 1 : std::size_t(kChanges), rows.size(), elapsed};
}

}  // namespace

int main()
{
    try {
        std::cout
            << std::fixed << std::setprecision(2)
            << "EnderSkull Release: 64 observers, 32 mock positions; 4 real skin keys; 128 disk edits\n";
        compare("World reads (simulated)", blocks);
        compare("Skin reads (SQLite memory + validation + serialization)", skins);
        compare("Frame distances (stationary)", [](bool indexed) { return frameRanks(indexed, false); });
        compare("Frame distances (walking)", [](bool indexed) { return frameRanks(indexed, true); });
        const auto skin = captureTexture(std::string(64 * 64 * 4, 'a'), 64, 64, 4).value();
        const JavaCompletion java{{JavaSource::Player, "notch"},
                                  std::make_shared<const JavaResult>(JavaSkin{"Notch", skin})};
        const BedrockWorker::Completion bedrock{
            "alex", std::make_shared<const BedrockResult>(HeadModel{"{}", std::string(kModelRgbaSize, 'b')})};
        compare("Java saves (SQLite memory)", [&](bool shared) { return lookups<JavaWorker>(shared, java); });
        compare("Bedrock saves (SQLite memory)",
                [&](bool shared) { return lookups<BedrockWorker>(shared, bedrock); });
        compare("Wear target map nodes (8 owners)", wearerSelection);
        compare("PlayerList bodies (128x128, no network)", spawnLists);
        compare("Transactions (temporary file, SQLite default durability)", writes);
        return 0;
    }
    catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
