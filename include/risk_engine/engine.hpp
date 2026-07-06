#pragma once
#include "types.hpp"
#include "risk_matrix.hpp"
#include "position_tracker.hpp"
#include "kill_switch.hpp"

namespace risk {

class RiskEngine {
public:
    RiskEngine(size_t max_symbols, int64_t max_drawdown)
        : matrix_(max_symbols), tracker_(max_symbols), max_drawdown_(max_drawdown) {}

    RiskMatrix&      matrix()  noexcept { return matrix_; }
    PositionTracker&  tracker() noexcept { return tracker_; }
    KillSwitch&       kill()    noexcept { return kill_switch_; }

    // The hot path. Every outgoing order passes through here. Order of
    // checks matters: cheapest / most-likely-to-short-circuit first.
    //   1. Kill switch  — single atomic load, checked first, halts everything.
    //   2. Symbol lookup — one cache-line fetch from the contiguous matrix.
    //   3. Size check    — pure comparison against pre-loaded limit.
    //   4. Price band    — comparison against a pre-loaded reference price.
    //   5. Position limit — uses the incrementally-maintained position, not
    //                        a recomputation.
    // All violations are accumulated (bitwise OR), not early-returned, so
    // the caller sees every rule an order broke in one pass.
    inline RiskResult check(const Order& order) noexcept {
        RiskResult result;

        if (kill_switch_.is_tripped()) {
            result.flags |= RISK_KILL_SWITCH;
            return result; // nothing else matters once halted
        }

        if (order.symbol >= matrix_.capacity()) {
            result.flags |= RISK_UNKNOWN_SYMBOL;
            return result;
        }

        const SymbolLimits& lim = matrix_.get(order.symbol);
        if (!lim.enabled) {
            result.flags |= RISK_UNKNOWN_SYMBOL;
            return result;
        }

        if (order.qty > lim.max_order_size) {
            result.flags |= RISK_OVER_MAX_ORDER_SIZE;
        }

        Price ref = lim.reference_price.load(std::memory_order_relaxed);
        if (ref > 0) {
            // deviation in bps = |price - ref| * 10000 / ref
            int64_t diff = order.price > ref ? (order.price - ref) : (ref - order.price);
            int64_t dev_bps = (diff * 10000) / ref;
            if (dev_bps > lim.price_band_bps) {
                result.flags |= RISK_PRICE_BAND_BREACH;
            }
        }

        // Project position AFTER this order fills, without mutating state —
        // pure arithmetic against the currently-cached position.
        int64_t signed_qty = (order.side == Side::Buy) ? order.qty : -order.qty;
        Notional projected = tracker_.position_notional(order.symbol, ref)
                              + signed_qty * order.price;
        Notional abs_projected = projected < 0 ? -projected : projected;
        if (abs_projected > lim.max_position) {
            result.flags |= RISK_POSITION_LIMIT;
        }

        // Drawdown is portfolio-wide, tracked incrementally — O(1) read.
        if (tracker_.drawdown() > max_drawdown_) {
            result.flags |= RISK_DRAWDOWN_BREACH;
        }

        return result;
    }

    // Called once an order is actually sent and later fills — updates the
    // incremental state that future check() calls will read.
    inline void on_fill(const Order& order) noexcept {
        tracker_.apply_fill(order.symbol, order.side, order.qty, order.price);
        if (tracker_.drawdown() > max_drawdown_) {
            kill_switch_.trip("max drawdown breached");
        }
    }

private:
    RiskMatrix       matrix_;
    PositionTracker  tracker_;
    KillSwitch       kill_switch_;
    int64_t          max_drawdown_;
};

} // namespace risk
