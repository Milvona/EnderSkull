#pragma once

#include "appearance/BedrockModel.h"
#include "world/HeadRows.h"

#include <filesystem>
#include <memory>
#include <span>

struct sqlite3;

namespace enderskull {

struct AvatarAppearance;

class Store {
  public:
    explicit Store(const std::filesystem::path &path);

    void saveSkin(const Texture &texture);
    [[nodiscard]] std::optional<std::string> savePersona(const AvatarAppearance &appearance);
    [[nodiscard]] std::optional<std::string> saveModel(const HeadModel &model);
    [[nodiscard]] bool hasSkin(std::string_view key) const;
    [[nodiscard]] std::optional<std::string> loadSkin(std::string_view key) const;
    [[nodiscard]] std::optional<ClassicSkin> loadClassicSkin(std::string_view key) const;
    [[nodiscard]] std::optional<std::string> loadPersona(std::string_view key) const;
    [[nodiscard]] std::optional<std::string> loadAnimatedPersona(std::string_view key) const;
    [[nodiscard]] std::optional<HeadModel> loadModel(std::string_view key) const;
    void writeHeads(std::span<const HeadWrite> changes);

    [[nodiscard]] ChunkHeads loadChunk(std::string_view dimension, ChunkPos chunk) const;

  private:
    struct CloseDatabase {
        void operator()(sqlite3 *db) const noexcept;
    };

    [[nodiscard]] std::optional<std::string> loadPersonaWire(std::string_view key) const;
    std::unique_ptr<sqlite3, CloseDatabase> mDb;
};

}  // namespace enderskull
