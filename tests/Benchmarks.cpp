#include "display/AnimatedSkins.h"
#include "platform/Crypto.h"
#include "storage/Store.h"
#include "world/BlockRound.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <map>
#include <stdexcept>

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
        compare("Transactions (temporary file, SQLite default durability)", writes);
        return 0;
    }
    catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
