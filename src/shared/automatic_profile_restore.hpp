#pragma once

#include <cstdint>

namespace vn_ime {

// One restoration belongs to one activation. An activation in the background,
// or a busy tray, defers it until this thread can handle foreground input.
// Completing it prevents later focus changes from overriding a user's mode.
class AutomaticProfileRestoreRetry {
public:
    static constexpr std::uint64_t kRetryIntervalMs = 500;

    void Begin() noexcept {
        pending_ = true;
        attempted_ = false;
        last_attempt_tick_ = 0;
    }

    void Cancel() noexcept {
        pending_ = false;
        attempted_ = false;
        last_attempt_tick_ = 0;
    }

    bool Pending() const noexcept { return pending_; }

    bool CanAttempt(std::uint64_t now) const noexcept {
        return pending_ && (!attempted_ || now < last_attempt_tick_ ||
                            now - last_attempt_tick_ >= kRetryIntervalMs);
    }

    void Attempted(std::uint64_t now) noexcept {
        attempted_ = true;
        last_attempt_tick_ = now;
    }

private:
    bool pending_ = false;
    bool attempted_ = false;
    std::uint64_t last_attempt_tick_ = 0;
};

}  // namespace vn_ime
