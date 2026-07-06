#pragma once
#include "types.hpp"
#include <vector>
#include <atomic>

namespace risk {

// ---------------------------------------------------------------------------
// Incremental aggregation.
//
// Naive approach: to know current exposure on a symbol, replay every past
// fill. That's O(n) per check and gets slower all day. Instead we keep a
// running position per symbol and a running realized-PnL/drawdown figure,
// and update both with O(1) work on every fill event. The risk check then
// just reads the current cached value — no iteration, ever.
//
// Everything here is std::atomic so multiple producer threads (e.g. one per
// exchange gateway) can post fills concurrently without a mutex. Position
// and cash are kept as plain integers (fixed-point), which are lock-free
// atomics on every mainstream platform — unlike atomic<double>.
// ---------------------------------------------------------------------------
class PositionTracker {
public:
    explicit PositionTracker(size_t max_symbols)
        : positions_(max_symbols), realized_pnl_(0), peak_pnl_(0) {}

    // Called from the hot path after a fill is confirmed. O(1), lock-free.
    // Returns the *new* position notional for this symbol so the caller can
    // immediately check it against the limit without a second lookup.
    inline Notional apply_fill(SymbolId id, Side side, Qty qty, Price price) noexcept {
        int64_t signed_qty = (side == Side::Buy) ? qty : -qty;
        positions_[id].qty.fetch_add(signed_qty, std::memory_order_relaxed);

        // Notional delta, scaled. Kept simple: realized PnL bookkeeping in a
        // production system would separate realized vs. unrealized and use
        // average cost; here we track a running cash flow as the drawdown
        // proxy the kill switch watches.
        Notional cash_delta = -signed_qty * price; // buying spends cash, selling receives it
        int64_t new_pnl = realized_pnl_.fetch_add(cash_delta, std::memory_order_relaxed) + cash_delta;

        // Incrementally track peak-to-date PnL for drawdown, again O(1),
        // no rescanning of history. compare_exchange loop handles races
        // between concurrent fill threads without losing an update.
        int64_t prev_peak = peak_pnl_.load(std::memory_order_relaxed);
        while (new_pnl > prev_peak &&
               !peak_pnl_.compare_exchange_weak(prev_peak, new_pnl, std::memory_order_relaxed)) {
            // retry with updated prev_peak
        }

        int64_t qty_now = positions_[id].qty.load(std::memory_order_relaxed);
        return qty_now * price; // signed notional exposure for this symbol
    }

    inline Notional position_notional(SymbolId id, Price ref_price) const noexcept {
        return positions_[id].qty.load(std::memory_order_relaxed) * ref_price;
    }

    inline int64_t realized_pnl() const noexcept {
        return realized_pnl_.load(std::memory_order_relaxed);
    }

    // Current drawdown from peak, always >= 0.
    inline int64_t drawdown() const noexcept {
        int64_t peak = peak_pnl_.load(std::memory_order_relaxed);
        int64_t pnl  = realized_pnl_.load(std::memory_order_relaxed);
        return peak > pnl ? (peak - pnl) : 0;
    }

private:
    struct alignas(64) PositionSlot {   // pad to avoid false sharing between symbols
        std::atomic<int64_t> qty{0};
        char _pad[56];
    };

    std::vector<PositionSlot> positions_;
    std::atomic<int64_t> realized_pnl_;
    std::atomic<int64_t> peak_pnl_;
};

} // namespace risk
