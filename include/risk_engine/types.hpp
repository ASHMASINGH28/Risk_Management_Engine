#pragma once
#include <cstdint>
#include <cstddef>

namespace risk {

// ---------------------------------------------------------------------------
// Fixed-point price/size representation.
//
// We deliberately avoid floating point in the hot path. Doubles are not
// guaranteed to be lock-free atomics on every platform, and float rounding
// makes risk comparisons ("is size > limit?") fuzzy at the boundary — the
// last thing you want in a risk engine. Everything is scaled integers.
// ---------------------------------------------------------------------------
using Price    = int64_t;   // price * PRICE_SCALE  (e.g. $123.45 -> 1234500)
using Qty      = int64_t;   // shares/contracts, whole units
using Notional = int64_t;   // price * qty, scaled  (used for exposure/PnL)

constexpr int64_t PRICE_SCALE = 10000;   // 4 decimal places of price precision

enum class Side : uint8_t { Buy = 0, Sell = 1 };

using SymbolId = uint32_t;  // dense index into the risk matrix / position table

// ---------------------------------------------------------------------------
// Bitwise risk flags.
//
// A single order can violate more than one rule at once (e.g. both oversized
// AND outside the price band). We OR every violation into one word instead
// of returning "first failure wins", so downstream compliance logging gets
// the full picture from a single field.
// ---------------------------------------------------------------------------
enum RiskFlag : uint32_t {
    RISK_NONE                 = 0,
    RISK_KILL_SWITCH          = 1u << 0,
    RISK_OVER_MAX_ORDER_SIZE  = 1u << 1,
    RISK_PRICE_BAND_BREACH    = 1u << 2,
    RISK_POSITION_LIMIT       = 1u << 3,
    RISK_DRAWDOWN_BREACH      = 1u << 4,
    RISK_UNKNOWN_SYMBOL       = 1u << 5,
};

struct Order {
    SymbolId symbol;
    Side     side;
    Qty      qty;
    Price    price;      // limit price of the outgoing order
    uint64_t ts_ns;       // origination timestamp, for latency measurement
};

// Result of a pre-trade check. `flags` is the bitwise-OR of every rule this
// order tripped; `passed()` is just flags == 0.
struct RiskResult {
    uint32_t flags = RISK_NONE;
    constexpr bool passed() const { return flags == RISK_NONE; }
};

} // namespace risk
