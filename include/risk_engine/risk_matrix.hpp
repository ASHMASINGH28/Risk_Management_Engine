#pragma once
#include "types.hpp"
#include <vector>
#include <stdexcept>
#include <atomic>

namespace risk {

// ---------------------------------------------------------------------------
// Per-symbol static/slow-changing limits.
//
// Design choice: this struct is padded to exactly one 64-byte cache line.
// The whole point of a "pre-calculated risk matrix" is that a lookup for
// symbol X is a single deterministic cache line fetch — no pointer chasing,
// no hashing, no false sharing with the neighbouring symbol's data. A
// std::vector<SymbolLimits> is index-addressed (limits_[symbol_id]) so the
// hot path never does a map/hash lookup.
//
// reference_price is updated continuously by the market data feed (best
// mid), so it's an atomic even though the rest of the struct is "slow
// changing" — we don't want the risk check ever tearing a read of it.
// ---------------------------------------------------------------------------
struct alignas(64) SymbolLimits {
    std::atomic<Price> reference_price{0};   // current mid, updated by mkt data
    Qty      max_order_size      = 0;        // hard cap per single order
    Notional max_position        = 0;        // absolute position notional cap
    uint32_t price_band_bps      = 0;        // allowed deviation from ref, in bps
    uint32_t enabled             = 0;        // 0 = symbol not configured/tradeable
    char     _pad[64 - sizeof(std::atomic<Price>) - sizeof(Qty) - sizeof(Notional)
                  - sizeof(uint32_t) - sizeof(uint32_t)];

    SymbolLimits() = default;
    // atomics aren't copyable by default; SymbolMatrix needs to move/resize
    // during setup (never on the hot path), so we provide explicit copy.
    SymbolLimits(const SymbolLimits& o)
        : reference_price(o.reference_price.load(std::memory_order_relaxed)),
          max_order_size(o.max_order_size),
          max_position(o.max_position),
          price_band_bps(o.price_band_bps),
          enabled(o.enabled) {}
};

static_assert(sizeof(SymbolLimits) == 64, "SymbolLimits must fit one cache line");

class RiskMatrix {
public:
    explicit RiskMatrix(size_t max_symbols) : limits_(max_symbols) {}

    // Setup-time only (not hot path). Called at start-of-day / config reload.
    void configure(SymbolId id, Qty max_order_size, Notional max_position,
                    uint32_t price_band_bps, Price initial_ref_price) {
        if (id >= limits_.size())
            throw std::out_of_range("symbol id exceeds risk matrix capacity");
        auto& l = limits_[id];
        l.max_order_size = max_order_size;
        l.max_position    = max_position;
        l.price_band_bps  = price_band_bps;
        l.reference_price.store(initial_ref_price, std::memory_order_relaxed);
        l.enabled = 1;
    }

    // Hot path: called on every market data tick to keep the price band
    // current. Relaxed store is sufficient — worst case a risk check uses a
    // price that's one tick stale, which is acceptable and self-corrects on
    // the next tick.
    inline void update_reference_price(SymbolId id, Price px) noexcept {
        limits_[id].reference_price.store(px, std::memory_order_relaxed);
    }

    // Hot path: single indexed lookup, one cache line, no branching to find it.
    inline const SymbolLimits& get(SymbolId id) const noexcept {
        return limits_[id];
    }

    size_t capacity() const noexcept { return limits_.size(); }

private:
    std::vector<SymbolLimits> limits_;
};

} // namespace risk
