#include "storage/Store.h"

#include "appearance/Appearance.h"
#include "platform/Crypto.h"

#include <format>
#include <sqlite3.h>
#include <stdexcept>

namespace enderskull {
namespace {

// The NBT key and the heads table remain compatible with the prototype.
constexpr auto kSchema = R"sql(
    PRAGMA foreign_keys = ON;
    CREATE TABLE IF NOT EXISTS skins (id TEXT PRIMARY KEY, rgba BLOB NOT NULL);
    CREATE TABLE IF NOT EXISTS heads (
        dim TEXT, x INTEGER, y INTEGER, z INTEGER,
        skin TEXT NOT NULL REFERENCES skins(id),
        yaw REAL NOT NULL, dx INTEGER NOT NULL, dz INTEGER NOT NULL,
        PRIMARY KEY (dim, x, z, y)
    );
)sql";

constexpr auto kChunkHeads = R"sql(
    SELECT x, y, z, skin, yaw, dx, dz
      FROM heads
     WHERE dim=?1 AND x BETWEEN ?2 AND ?2+15 AND z BETWEEN ?3 AND ?3+15
)sql";

void check(sqlite3 *db, int result, std::string_view operation)
{
    if (result != SQLITE_OK) {
        const char *message = db ? sqlite3_errmsg(db) : sqlite3_errstr(result);
        throw std::runtime_error(std::format("SQLite {}: {}", operation, message));
    }
}

class Statement {
  public:
    Statement(sqlite3 *db, const char *sql) : mDb(db)
    {
        sqlite3_stmt *statement = nullptr;
        const auto result = sqlite3_prepare_v2(db, sql, -1, &statement, nullptr);
        mStatement.reset(statement);
        check(db, result, "prepare");
    }

    void bind(int index, std::string_view value) const
    {
        const auto result =
            sqlite3_bind_text64(get(), index, value.data(), value.size(), SQLITE_TRANSIENT, SQLITE_UTF8);
        check(mDb, result, "bind text");
    }

    void bind(int index, int value) const
    {
        check(mDb, sqlite3_bind_int(get(), index, value), "bind integer");
    }
    void bind(int index, double value) const
    {
        check(mDb, sqlite3_bind_double(get(), index, value), "bind real");
    }

    void bindBlob(int index, std::string_view value) const
    {
        check(mDb, sqlite3_bind_blob64(get(), index, value.data(), value.size(), SQLITE_TRANSIENT),
              "bind blob");
    }

    [[nodiscard]] bool next() const
    {
        const auto result = sqlite3_step(get());
        if (result == SQLITE_ROW) {
            return true;
        }
        if (result != SQLITE_DONE) {
            check(mDb, result, "step");
        }
        return false;
    }

    void execute() const
    {
        if (next()) {
            throw std::logic_error("Unexpected SQLite result row");
        }
    }

    void reset() const
    {
        check(mDb, sqlite3_reset(get()), "reset statement");
    }

    [[nodiscard]] int integer(int idx) const
    {
        return sqlite3_column_int(get(), idx);
    }
    [[nodiscard]] double real(int idx) const
    {
        return sqlite3_column_double(get(), idx);
    }

    [[nodiscard]] std::string text(int idx) const
    {
        const auto *value = reinterpret_cast<const char *>(sqlite3_column_text(get(), idx));
        return columnString(idx, value);
    }

    [[nodiscard]] std::string blob(int idx) const
    {
        const auto *value = static_cast<const char *>(sqlite3_column_blob(get(), idx));
        return columnString(idx, value);
    }

  private:
    [[nodiscard]] sqlite3_stmt *get() const
    {
        return mStatement.get();
    }

    [[nodiscard]] std::string columnString(int idx, const char *value) const
    {
        return value ? std::string(value, static_cast<std::size_t>(sqlite3_column_bytes(get(), idx)))
                     : std::string{};
    }

    sqlite3 *mDb;
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> mStatement{nullptr, sqlite3_finalize};
};

class HeadTransaction {
  public:
    explicit HeadTransaction(sqlite3 *db, bool batch) : mDb(batch ? db : nullptr)
    {
        if (mDb) {
            check(mDb, sqlite3_exec(mDb, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr), "begin head batch");
        }
    }

    HeadTransaction(const HeadTransaction &) = delete;
    HeadTransaction &operator=(const HeadTransaction &) = delete;

    ~HeadTransaction()
    {
        if (mDb) {
            sqlite3_exec(mDb, "ROLLBACK", nullptr, nullptr, nullptr);
        }
    }

    void commit()
    {
        if (mDb) {
            check(mDb, sqlite3_exec(mDb, "COMMIT", nullptr, nullptr, nullptr), "commit head batch");
            mDb = nullptr;
        }
    }

  private:
    sqlite3 *mDb;
};

void bindPosition(const Statement &stmt, std::string_view dimension, BlockPos pos)
{
    stmt.bind(1, dimension);
    stmt.bind(2, pos.x);
    stmt.bind(3, pos.y);
    stmt.bind(4, pos.z);
}

bool hasSkinColumn(sqlite3 *db, std::string_view name)
{
    const Statement stmt(db, "SELECT 1 FROM pragma_table_info('skins') WHERE name=?1");
    stmt.bind(1, name);
    return stmt.next();
}

}  // namespace

void Store::CloseDatabase::operator()(sqlite3 *db) const noexcept
{
    sqlite3_close(db);
}

Store::Store(const std::filesystem::path &path)
{
    const auto utf8 = path.u8string();
    sqlite3 *db = nullptr;
    const auto result = sqlite3_open_v2(reinterpret_cast<const char *>(utf8.c_str()), &db,
                                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    mDb.reset(db);
    check(db, result, "open");
    check(db, sqlite3_busy_timeout(db, 100), "set busy timeout");
    check(db, sqlite3_exec(db, kSchema, nullptr, nullptr, nullptr), "initialize schema");
    if (!hasSkinColumn(db, "persona_v1")) {
        check(db, sqlite3_exec(db, "ALTER TABLE skins ADD COLUMN persona_v1 BLOB", nullptr, nullptr, nullptr),
              "add Persona snapshot column");
    }
    if (!hasSkinColumn(db, "model_v1")) {
        check(db, sqlite3_exec(db, "ALTER TABLE skins ADD COLUMN model_v1 BLOB", nullptr, nullptr, nullptr),
              "add offline Bedrock model column");
    }
    if (!hasSkinColumn(db, "classic_v1")) {
        check(db, sqlite3_exec(db, "ALTER TABLE skins ADD COLUMN classic_v1 BLOB", nullptr, nullptr, nullptr),
              "add full classic skin column");
    }
}

void Store::saveSkin(const Texture &texture)
{
    const Statement stmt(mDb.get(), "INSERT OR IGNORE INTO skins (id, rgba, classic_v1) VALUES (?1, ?2, ?3)");
    stmt.bind(1, texture.key);
    stmt.bindBlob(2, texture.rgba);
    if (const auto &classic = texture.classic) {
        if (textureWidth(classic->rgba.size()) == 0 || classic->rgba.size() != texture.rgba.size() ||
            texture.key != classicSkinKey(classic->rgba, classic->slim)) {
            throw std::invalid_argument("Classic skin payload does not match the snapshot key");
        }
        std::string data(1, classic->slim ? '\x01' : '\0');
        data.append(classic->rgba);
        stmt.bindBlob(3, data);
    }
    stmt.execute();
}

std::optional<std::string> Store::savePersona(const AvatarAppearance &appearance)
{
    if (!appearance.persona) {
        return std::nullopt;
    }
    auto key = avatarSkinId(appearance.before_full_id, appearance.after_full_id, true);
    const auto wire = protocol::serializePersonaSkin(appearance, key);
    if (!validStoredPersona(key, wire)) {
        return std::nullopt;
    }
    // Legacy readers skip an empty RGBA value. The existing placement FK still points to skins.id.
    const Statement stmt(mDb.get(),
                         "INSERT OR IGNORE INTO skins (id, rgba, persona_v1) VALUES (?1, X'', ?2)");
    stmt.bind(1, key);
    stmt.bindBlob(2, wire);
    stmt.execute();
    return key;
}

std::optional<std::string> Store::saveModel(const HeadModel &model)
{
    if (model.rgba.size() != kModelRgbaSize || model.geometry.empty() ||
        model.geometry.size() > kMaxModelGeometry) {
        return std::nullopt;
    }
    // A fixed-size atlas followed by geometry. Old DLLs skip the empty classic RGBA column.
    const auto data = model.rgba + model.geometry;
    auto key = "model-" + sha256(data);
    const Statement stmt(mDb.get(), "INSERT OR IGNORE INTO skins (id, rgba, model_v1) VALUES (?1, X'', ?2)");
    stmt.bind(1, key);
    stmt.bindBlob(2, data);
    stmt.execute();
    return key;
}

bool Store::hasSkin(std::string_view key) const
{
    const Statement stmt(mDb.get(), "SELECT 1 FROM skins WHERE id=?1");
    stmt.bind(1, key);
    return stmt.next();
}

std::optional<std::string> Store::loadSkin(std::string_view key) const
{
    const Statement stmt(mDb.get(), "SELECT rgba FROM skins WHERE id=?1");
    stmt.bind(1, key);
    if (!stmt.next()) {
        return std::nullopt;
    }
    return stmt.blob(0);
}

std::optional<ClassicSkin> Store::loadClassicSkin(std::string_view key) const
{
    if (!isClassicSkinKey(key)) {
        return std::nullopt;
    }
    const Statement stmt(mDb.get(),
                         "SELECT classic_v1 FROM skins "
                         "WHERE id=?1 AND typeof(classic_v1)='blob' AND length(classic_v1) IN (?2, ?3)");
    stmt.bind(1, key);
    stmt.bind(2, 1 + 64 * 64 * 4);
    stmt.bind(3, 1 + 128 * 128 * 4);
    if (!stmt.next()) {
        return std::nullopt;
    }
    auto data = stmt.blob(0);
    const bool slim = data.front() == '\x01';
    if (!slim && data.front() != '\0') {
        return std::nullopt;
    }
    data.erase(0, 1);
    if (key != classicSkinKey(data, slim)) {
        return std::nullopt;
    }
    return ClassicSkin{std::move(data), slim};
}

std::optional<std::string> Store::loadPersonaWire(std::string_view key) const
{
    if (!isPersonaKey(key)) {
        return std::nullopt;
    }
    const Statement stmt(mDb.get(),
                         "SELECT persona_v1 FROM skins WHERE id=?1 AND length(persona_v1) BETWEEN 1 AND ?2");
    stmt.bind(1, key);
    stmt.bind(2, static_cast<int>(kMaxStoredPersona));
    if (!stmt.next()) {
        return std::nullopt;
    }
    return stmt.blob(0);
}

std::optional<std::string> Store::loadPersona(std::string_view key) const
{
    auto wire = loadPersonaWire(key);
    if (!wire || !validStoredPersona(key, *wire)) {
        return std::nullopt;
    }
    return wire;
}

std::optional<std::string> Store::loadAnimatedPersona(std::string_view key) const
{
    const auto wire = loadPersonaWire(key);
    // Preparing the no-pack skin also verifies the complete wire format and content key.
    return wire ? prepareAnimatedPersona(key, *wire) : std::nullopt;
}

std::optional<HeadModel> Store::loadModel(std::string_view key) const
{
    if (!isModelKey(key)) {
        return std::nullopt;
    }
    const Statement stmt(mDb.get(),
                         "SELECT model_v1 FROM skins WHERE id=?1 AND length(model_v1) BETWEEN ?2 AND ?3");
    stmt.bind(1, key);
    stmt.bind(2, static_cast<int>(kModelRgbaSize + 1));
    stmt.bind(3, static_cast<int>(kModelRgbaSize + kMaxModelGeometry));
    if (!stmt.next()) {
        return std::nullopt;
    }
    auto data = stmt.blob(0);
    if (key.substr(6) != sha256(data)) {
        return std::nullopt;
    }
    auto geometry = data.substr(kModelRgbaSize);
    data.resize(kModelRgbaSize);
    return HeadModel{std::move(geometry), std::move(data)};
}

void Store::writeHeads(std::span<const HeadWrite> changes)
{
    HeadTransaction transaction(mDb.get(), changes.size() > 1);
    std::optional<Statement> upsert, erase;
    for (const auto &[dimension, pos, head] : changes) {
        if (head) {
            if (!upsert) {
                upsert.emplace(mDb.get(), "INSERT OR REPLACE INTO heads (dim, x, y, z, skin, yaw, dx, dz) "
                                          "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)");
            }
            bindPosition(*upsert, dimension, pos);
            upsert->bind(5, head->skin_key);
            upsert->bind(6, static_cast<double>(head->facing.yaw));
            upsert->bind(7, head->facing.dx);
            upsert->bind(8, head->facing.dz);
            upsert->execute();
            upsert->reset();
        }
        else {
            if (!erase) {
                erase.emplace(mDb.get(), "DELETE FROM heads WHERE dim=?1 AND x=?2 AND y=?3 AND z=?4");
            }
            bindPosition(*erase, dimension, pos);
            erase->execute();
            erase->reset();
        }
    }
    transaction.commit();
}

ChunkHeads Store::loadChunk(std::string_view dimension, ChunkPos chunk) const
{
    const Statement stmt(mDb.get(), kChunkHeads);
    stmt.bind(1, dimension);
    stmt.bind(2, chunk.x * 16);
    stmt.bind(3, chunk.z * 16);
    ChunkHeads heads;
    while (stmt.next()) {
        heads.emplace_back(
            BlockPos{stmt.integer(0), stmt.integer(1), stmt.integer(2)},
            Head{stmt.text(3), {static_cast<float>(stmt.real(4)), stmt.integer(5), stmt.integer(6)}});
    }
    return heads;
}

}  // namespace enderskull
