#pragma once
#include <atomic>

namespace risk {

// ---------------------------------------------------------------------------
// Global kill switch.
//
// This is checked as the FIRST thing in every single order's risk check —
// it must be as cheap as physically possible, because it's on every hot
// path invocation whether or not it's ever tripped. std::atomic<bool> with
// relaxed loads compiles down to a single load + branch on x86_64; no lock
// prefix needed for a load, and the branch predictor will treat "false" as
// the overwhelmingly likely path.
//
// Trip conditions are decided elsewhere (e.g. PositionTracker::drawdown()
// exceeding a threshold, or a human hitting a panic button) and call
// trip(). Once tripped, every order fails closed until an operator calls
// reset() — resetting is intentionally not automatic.
// ---------------------------------------------------------------------------
class KillSwitch {
public:
    inline bool is_tripped() const noexcept {
        return engaged_.load(std::memory_order_relaxed);
    }

    inline void trip(const char* reason) noexcept {
        // memory_order_release so that any thread that subsequently observes
        // is_tripped()==true (with acquire/relaxed load, relaxed is fine
        // here since we don't publish other state through this flag) knows
        // the halt is in effect. reason_ is best-effort diagnostics, not
        // safety-critical, so a plain store is fine.
        reason_ = reason;
        engaged_.store(true, std::memory_order_release);
    }

    inline void reset() noexcept {
        engaged_.store(false, std::memory_order_release);
        reason_ = nullptr;
    }

    const char* reason() const noexcept { return reason_; }

private:
    std::atomic<bool> engaged_{false};
    const char* reason_ = nullptr; // diagnostic only, not synchronized further
};

} // namespace risk
