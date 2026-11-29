#include "java_worker.h"

#include <algorithm>
#include <exception>
#include <map>
#include <utility>

namespace enderskull {
namespace {

using namespace std::chrono_literals;

constexpr std::size_t kMaxPending = 8;
constexpr std::size_t kMaxCached = 64;

auto cacheLifetime(const JavaKey &key, const JavaResult &result)
{
    if (const auto *error = std::get_if<JavaError>(&result)) {
        return *error == JavaError::Unavailable ? 5s : 30s;
    }
    return key.source == JavaSource::Player ? 600s : 3600s;
}

}  // namespace

JavaWorker::JavaWorker(Load load)
    : thread_([this, load = std::move(load)](std::stop_token stop) { run(stop, load); })
{
}

bool JavaWorker::submit(const JavaKey &key)
{
    const std::scoped_lock lock(mutex_);
    if (pending_.contains(key)) {
        return true;
    }
    if (pending_.size() >= kMaxPending) {
        return false;
    }
    const auto pending = pending_.insert(key).first;
    try {
        queue_.push_back({key, Clock::now()});
    }
    catch (...) {
        pending_.erase(pending);
        throw;
    }
    wake_.notify_one();
    return true;
}

std::vector<JavaCompletion> JavaWorker::takeCompleted()
{
    const std::scoped_lock lock(mutex_);
    for (const auto &item : completed_) {
        pending_.erase(item.key);
    }
    return std::exchange(completed_, {});
}

void JavaWorker::run(std::stop_token stop, const Load &load)
{
    struct Cached {
        JavaResult result;
        Clock::time_point expires;
    };
    std::map<JavaKey, Cached> cache;

    while (!stop.stop_requested()) {
        std::unique_lock lock(mutex_);
        if (!wake_.wait(lock, stop, [this] { return !queue_.empty(); }) || stop.stop_requested()) {
            return;
        }
        auto [key, queued_at] = std::move(queue_.front());
        queue_.pop_front();
        lock.unlock();

        const auto now = Clock::now();
        JavaResult result = JavaError::Unavailable;
        if (const auto it = cache.find(key); it != cache.end() && it->second.expires > now) {
            result = it->second.result;
        }
        else if (now - queued_at < 10s) {
            try {
                result = load(key, stop);
            }
            catch (const std::exception &) {
                result = JavaError::Unavailable;
            }
            if (stop.stop_requested()) {
                return;
            }
            if (!cache.contains(key) && cache.size() >= kMaxCached) {
                const auto oldest = std::ranges::min_element(
                    cache, {}, [](const auto &entry) { return entry.second.expires; });
                cache.erase(oldest);
            }
            cache.insert_or_assign(key, Cached{result, Clock::now() + cacheLifetime(key, result)});
        }

        lock.lock();
        completed_.push_back({std::move(key), std::move(result)});
    }
}

}  // namespace enderskull
