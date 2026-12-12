#pragma once

#include "commands/Messages.h"
#include "lookup/BedrockLookup.h"
#include "lookup/JavaSkin.h"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace enderskull {

class Store;

struct BedrockRequest {
    std::string key;
    std::string display_name;
};

struct LookupHead {
    std::string key;
    std::string title;
};

using LookupOutcome = std::variant<LookupHead, messages::Text>;

struct PrepareHead {
    Store &store;
    messages::Language language;

    [[nodiscard]] LookupOutcome operator()(const JavaResult &result) const;
    [[nodiscard]] LookupOutcome operator()(const BedrockResult &result) const;
    [[nodiscard]] std::string_view title(const LookupHead &head, const JavaKey &) const
    {
        return head.title;
    }
    [[nodiscard]] std::string title(const LookupHead &, const BedrockRequest &request) const
    {
        return messages::kPlayerHead.get(language, request.display_name);
    }
};

// A worker can complete after everybody has disconnected. Save only on the first live match.
template <typename Worker> class LookupBatch {
    using Completion = typename Worker::Completion;

  public:
    explicit LookupBatch(std::optional<Worker> &worker)
        : LookupBatch(worker ? worker->takeCompleted() : std::vector<Completion>{})
    {
    }

    explicit LookupBatch(std::vector<Completion> completed)
        : mCompleted(std::move(completed)), mOutcomes(mCompleted.size())
    {
    }

    [[nodiscard]] bool empty() const noexcept
    {
        return mCompleted.empty();
    }

    template <typename Request, typename Prepare, typename Deliver>
    void deliver(std::optional<Request> &pending, const Prepare &prepare, const Deliver &deliver)
    {
        if (!pending || empty()) {
            return;
        }
        const auto it = std::ranges::find(mCompleted, keyOf(*pending), &Completion::key);
        if (it == mCompleted.end()) {
            return;
        }
        auto request = std::move(*pending);
        pending.reset();  // A callback may submit another request.
        auto &outcome = mOutcomes[it - mCompleted.begin()];
        if (!outcome) {
            // Report a failed save once. Later waiters must not retry a failed write this tick.
            outcome.emplace(messages::kCreateFailed);
            *outcome = prepare(*it->result);
        }
        deliver(request, std::as_const(*outcome));
    }

  private:
    static const JavaKey &keyOf(const JavaKey &request)
    {
        return request;
    }
    static const std::string &keyOf(const BedrockRequest &request)
    {
        return request.key;
    }

    std::vector<Completion> mCompleted;
    std::vector<std::optional<LookupOutcome>> mOutcomes;
};

}  // namespace enderskull
