#pragma once

#include "java_skin.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

namespace enderskull {

struct JavaCompletion {
    JavaKey key;
    JavaResult result;
};

class JavaWorker {
  public:
    using Load = std::function<JavaResult(const JavaKey &, std::stop_token)>;
    explicit JavaWorker(Load load = loadJavaSkin);

    // A key already queued or completed (but not yet collected) shares the same result.
    [[nodiscard]] bool submit(const JavaKey &key);
    [[nodiscard]] std::vector<JavaCompletion> takeCompleted();

  private:
    using Clock = std::chrono::steady_clock;
    struct Job {
        JavaKey key;
        Clock::time_point queued_at;
    };

    void run(std::stop_token stop, const Load &load);

    std::mutex mutex_;
    std::condition_variable_any wake_;
    std::deque<Job> queue_;
    std::set<JavaKey> pending_;
    std::vector<JavaCompletion> completed_;
    std::jthread thread_;  // Stops and joins before the other members are destroyed.
};

}  // namespace enderskull
