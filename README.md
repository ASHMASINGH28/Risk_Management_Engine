# Real-Time Pre-Trade Risk Management Engine

A C++20 skeleton for a sub-microsecond pre-trade risk checker, built around
the three techniques from the design brief.

## Build & run

```
make run
```

Requires g++ with C++20 support (tested on g++ 13). No external
dependencies — pthreads only.

## Structure

```
include/risk_engine/
  types.hpp            Order, RiskResult, bitwise RiskFlag enum
  risk_matrix.hpp       Pre-Calculated Risk Matrix
  position_tracker.hpp  Incremental Aggregation
  kill_switch.hpp        Kill-Switch Concurrency
  engine.hpp            Ties the three together into RiskEngine::check()
src/main.cpp            Correctness demo + latency benchmark + concurrency stress test
```

## How each requirement is implemented

**Pre-Calculated Risk Matrix** (`risk_matrix.hpp`)
Limits live in a `std::vector<SymbolLimits>` indexed directly by a dense
`SymbolId` integer — no hash map, no pointer chasing. `SymbolLimits` is
padded with `static_assert(sizeof(SymbolLimits) == 64)` so each symbol's
limits occupy exactly one cache line and a lookup is one deterministic
cache-line fetch.

**Incremental Aggregation** (`position_tracker.hpp`)
`PositionTracker::apply_fill()` updates position and running PnL in O(1)
using `fetch_add` on plain integer atomics — never replays order history.
Peak-PnL (for drawdown) is maintained with a compare-exchange loop so
concurrent fill threads never lose an update. Position slots are padded to
64 bytes to avoid false sharing between symbols updated by different threads.

**Kill-Switch Concurrency** (`kill_switch.hpp`)
A single `std::atomic<bool>`, checked first in every `check()` call with a
relaxed load (cheapest possible instruction — a load + branch, no lock
prefix). `trip()` uses release semantics so the halt is visible to every
other thread immediately, with no polling delay. Reset is a deliberate,
separate operator action — never automatic.

## Benchmark results (this container, single run)

```
p50:   44 ns
p99:   66 ns
p99.9: 202 ns
```

Numbers will vary by machine/load — run `make run` yourself to get numbers
for your target hardware. The important structural property, not the exact
number, is that `check()` does zero heap allocation, zero locks, and zero
O(n) scans on the hot path.

## Known simplifications (intentional, for a v0)

- PnL/drawdown is a simple running-cash-flow proxy, not true mark-to-market
  realized/unrealized separation with average-cost accounting.
- No FIX/exchange gateway integration — `Order`/`on_fill` are plain structs
  you'd wire up to your actual market data and OMS.
- Single flat drawdown limit engine-wide rather than per-desk/per-strategy.
- No persistence/replay log for post-trade audit (regulators will want this
  in a real system — every reject should be logged with a timestamp and
  reason, ideally to a lock-free ring buffer so logging doesn't add hot-path
  latency).

## Natural next steps

1. Wire a real market data feed into `RiskMatrix::update_reference_price()`.
2. Add a lock-free SPSC/MPSC ring buffer for order intake so `check()` is
   called from a single dedicated thread pinned to an isolated core.
3. Add an audit log (async, off the hot path) for every reject.
4. Per-strategy / per-desk drawdown limits instead of one engine-wide value.
5. Replace `-march=native` with the specific target CPU flags for your
   deployment box before going anywhere near production.
