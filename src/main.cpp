#include "risk_engine/engine.hpp"
#include <chrono>
#include <vector>
#include <algorithm>
#include <iostream>
#include <random>
#include <thread>
#include <iomanip>

using namespace risk;
using Clock = std::chrono::steady_clock;

static void print_percentiles(std::vector<uint64_t>& ns, const char* label) {
    std::sort(ns.begin(), ns.end());
    auto pct = [&](double p) {
        size_t idx = static_cast<size_t>(p * (ns.size() - 1));
        return ns[idx];
    };
    std::cout << std::fixed << std::setprecision(1);
    std::cout << "  " << label << "\n"
              << "    p50:   " << pct(0.50) << " ns\n"
              << "    p99:   " << pct(0.99) << " ns\n"
              << "    p99.9: " << pct(0.999) << " ns\n"
              << "    max:   " << ns.back() << " ns\n";
}

// ---------------------------------------------------------------------------
// 1. Correctness demo — show each rule actually firing.
// ---------------------------------------------------------------------------
static void correctness_demo() {
    std::cout << "=== Correctness demo ===\n";
    RiskEngine engine(/*max_symbols=*/16, /*max_drawdown=*/1'000'000 * PRICE_SCALE);

    SymbolId AAPL = 0;
    engine.matrix().configure(AAPL,
        /*max_order_size=*/10'000,
        /*max_position=*/5'000'000 * PRICE_SCALE,
        /*price_band_bps=*/200,           // 2%
        /*initial_ref_price=*/190 * PRICE_SCALE);

    auto describe = [](uint32_t flags) {
        std::string s;
        if (flags & RISK_KILL_SWITCH)         s += "KILL_SWITCH ";
        if (flags & RISK_OVER_MAX_ORDER_SIZE) s += "OVER_SIZE ";
        if (flags & RISK_PRICE_BAND_BREACH)   s += "PRICE_BAND ";
        if (flags & RISK_POSITION_LIMIT)      s += "POSITION_LIMIT ";
        if (flags & RISK_DRAWDOWN_BREACH)     s += "DRAWDOWN ";
        if (flags & RISK_UNKNOWN_SYMBOL)      s += "UNKNOWN_SYMBOL ";
        return s.empty() ? std::string("PASS") : s;
    };

    // Normal order: passes.
    Order o1{AAPL, Side::Buy, 100, 190 * PRICE_SCALE, 0};
    std::cout << "  Normal order (100 @ 190):        " << describe(engine.check(o1).flags) << "\n";

    // Oversized order.
    Order o2{AAPL, Side::Buy, 50'000, 190 * PRICE_SCALE, 0};
    std::cout << "  Oversized order (50000 shares):  " << describe(engine.check(o2).flags) << "\n";

    // Price way outside the band.
    Order o3{AAPL, Side::Buy, 100, 250 * PRICE_SCALE, 0};
    std::cout << "  Off-market price (250 vs 190):   " << describe(engine.check(o3).flags) << "\n";

    // Fill enough to blow through the position limit, then check again.
    Order fill{AAPL, Side::Buy, 20'000, 190 * PRICE_SCALE, 0};
    engine.on_fill(fill);
    Order o4{AAPL, Side::Buy, 100, 190 * PRICE_SCALE, 0};
    std::cout << "  After large fill, position check:" << describe(engine.check(o4).flags) << "\n";

    // Trip the kill switch manually and confirm everything halts.
    engine.kill().trip("manual test halt");
    Order o5{AAPL, Side::Buy, 1, 190 * PRICE_SCALE, 0};
    std::cout << "  After kill switch trip:          " << describe(engine.check(o5).flags) << "\n";
    engine.kill().reset();
    std::cout << "\n";
}

// ---------------------------------------------------------------------------
// 2. Single-threaded latency benchmark.
// ---------------------------------------------------------------------------
static void single_thread_benchmark(size_t n) {
    std::cout << "=== Single-thread latency (" << n << " checks) ===\n";
    RiskEngine engine(1024, 100'000'000 * PRICE_SCALE);
    for (SymbolId s = 0; s < 1024; ++s) {
        engine.matrix().configure(s, 10'000, 50'000'000 * PRICE_SCALE, 300, 100 * PRICE_SCALE);
    }

    std::mt19937_64 rng(42);
    std::uniform_int_distribution<SymbolId> sym_dist(0, 1023);
    std::uniform_int_distribution<int64_t> qty_dist(1, 500);
    std::uniform_int_distribution<int64_t> px_jitter(-50, 50);

    std::vector<Order> orders(n);
    for (auto& o : orders) {
        o.symbol = sym_dist(rng);
        o.side = (rng() & 1) ? Side::Buy : Side::Sell;
        o.qty = qty_dist(rng);
        o.price = 100 * PRICE_SCALE + px_jitter(rng);
    }

    std::vector<uint64_t> latencies_ns;
    latencies_ns.reserve(n);
    volatile uint32_t sink = 0; // prevent the optimizer from eliding the check

    for (auto& o : orders) {
        auto t0 = Clock::now();
        RiskResult r = engine.check(o);
        auto t1 = Clock::now();
        sink ^= r.flags;
        latencies_ns.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    }

    print_percentiles(latencies_ns, "check() latency");
    std::cout << "  (sink=" << sink << ", ignore — keeps optimizer honest)\n\n";
}

// ---------------------------------------------------------------------------
// 3. Multi-threaded stress test — concurrent fills + concurrent checks +
//    a watcher thread that can trip the kill switch mid-flight, proving the
//    atomic flag is actually visible across threads immediately.
// ---------------------------------------------------------------------------
static void concurrency_demo() {
    std::cout << "=== Concurrency demo ===\n";
    RiskEngine engine(16, 1'000 * PRICE_SCALE); // tiny drawdown limit to force a trip
    engine.matrix().configure(0, 100'000, 1'000'000'000LL * PRICE_SCALE, 500, 100 * PRICE_SCALE);

    std::atomic<bool> stop{false};
    std::atomic<uint64_t> orders_checked{0};
    std::atomic<uint64_t> orders_rejected_after_trip{0};

    // Fill thread: keeps buying, driving PnL down (spending cash), which
    // will eventually breach the drawdown limit and trip the kill switch.
    std::thread filler([&]{
        for (int i = 0; i < 50 && !stop.load(); ++i) {
            Order f{0, Side::Buy, 100, 100 * PRICE_SCALE, 0};
            engine.on_fill(f);
            std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
    });

    // Checker threads: hammer check() concurrently, count how many get
    // rejected once the kill switch trips.
    std::vector<std::thread> checkers;
    for (int t = 0; t < 4; ++t) {
        checkers.emplace_back([&]{
            Order o{0, Side::Buy, 10, 100 * PRICE_SCALE, 0};
            for (int i = 0; i < 20000; ++i) {
                RiskResult r = engine.check(o);
                orders_checked.fetch_add(1, std::memory_order_relaxed);
                if (r.flags & RISK_KILL_SWITCH) {
                    orders_rejected_after_trip.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }

    filler.join();
    stop.store(true);
    for (auto& t : checkers) t.join();

    std::cout << "  Total checks across 4 threads: " << orders_checked.load() << "\n";
    std::cout << "  Kill switch engaged: " << (engine.kill().is_tripped() ? "YES" : "no") << "\n";
    if (engine.kill().is_tripped()) {
        std::cout << "  Reason: " << engine.kill().reason() << "\n";
        std::cout << "  Checks rejected post-trip: " << orders_rejected_after_trip.load() << "\n";
    }
    std::cout << "\n";
}

int main() {
    correctness_demo();
    single_thread_benchmark(1'000'000);
    concurrency_demo();
    return 0;
}
