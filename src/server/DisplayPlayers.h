#pragma once

#include <endstone/server.h>
#include <optional>
#include <span>
#include <vector>

namespace enderskull {

// The SDK builds a new vector on every call. Share it lazily, only within this synchronous tick.
class DisplayPlayers {
  public:
    explicit DisplayPlayers(const endstone::Server &server) : mServer(server)
    {
    }

    [[nodiscard]] std::span<endstone::Player *const> online()
    {
        if (!mPlayers) {
            mPlayers = mServer.getOnlinePlayers();
        }
        return *mPlayers;
    }

  private:
    const endstone::Server &mServer;
    std::optional<std::vector<endstone::Player *>> mPlayers;
};

}  // namespace enderskull
