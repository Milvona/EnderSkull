#pragma once

#include <exception>
#include <utility>

namespace enderskull {

class SendScope {
  public:
    explicit SendScope(bool &sending) noexcept : mSending(sending), mPrevious(std::exchange(sending, true))
    {
    }
    SendScope(const SendScope &) = delete;
    SendScope &operator=(const SendScope &) = delete;
    ~SendScope()
    {
        mSending = mPrevious;
    }

  private:
    bool &mSending;
    bool mPrevious;
};

// Every rollback action runs even if a prior send failed. Report the first failure at the boundary.
class Cleanup {
  public:
    template <typename Action> void attempt(Action &&action) noexcept
    {
        try {
            std::forward<Action>(action)();
        }
        catch (...) {
            if (!mFailure) {
                mFailure = std::current_exception();
            }
        }
    }

    void rethrow() const
    {
        if (mFailure) {
            std::rethrow_exception(mFailure);
        }
    }

  private:
    std::exception_ptr mFailure;
};

}  // namespace enderskull
