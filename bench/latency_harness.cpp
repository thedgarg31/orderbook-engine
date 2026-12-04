// Per-operation latency percentiles from a synthetic order flow.
//
// Usage: latency_harness [op_count] [seed]
//
// Each operation is timed individually with std::chrono::steady_clock, so the
// numbers include the clock's own read cost (printed first so you can subtract
// it mentally). Throughput benchmarks live in bench_orderbook.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "flow_generator.hpp"
#include "ob/order_book.hpp"

namespace {

using Clock = std::chrono::steady_clock;
using ob::bench::OpType;

constexpr std::array<const char*, 4> kOpNames{"limit", "market", "cancel", "modify"};

std::int64_t nanosBetween(Clock::time_point a, Clock::time_point b) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count();
}

std::int64_t percentile(const std::vector<std::int64_t>& sorted, double p) {
    if (sorted.empty()) return 0;
    const auto index = static_cast<std::size_t>(p * static_cast<double>(sorted.size() - 1));
    return sorted[index];
}

// Median cost of back-to-back clock reads.
std::int64_t clockOverhead() {
    std::vector<std::int64_t> samples(100'000);
    for (auto& s : samples) {
        const auto a = Clock::now();
        const auto b = Clock::now();
        s = nanosBetween(a, b);
    }
    std::sort(samples.begin(), samples.end());
    return percentile(samples, 0.5);
}

void runFlow(ob::OrderBook& book, const std::vector<ob::bench::Op>& ops,
             std::array<std::vector<std::int64_t>, 4>* latencies) {
    for (const auto& op : ops) {
        const auto start = Clock::now();
        ob::bench::apply(book, op);
        const auto end = Clock::now();
        if (latencies != nullptr) {
            (*latencies)[static_cast<std::size_t>(op.type)].push_back(nanosBetween(start, end));
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    const std::size_t count = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 1'000'000;
    const std::uint64_t seed = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 42;

    const auto ops = ob::bench::generateFlow({.count = count, .seed = seed});
    ob::NullListener listener;

    // Warm-up pass on a throwaway book: faults in code pages and the branch
    // predictor so the measured pass reflects steady state.
    {
        auto warm = std::make_unique<ob::OrderBook>(ob::bench::kBenchBook, listener);
        runFlow(*warm, ops, nullptr);
    }

    std::array<std::vector<std::int64_t>, 4> latencies;
    for (auto& v : latencies) v.reserve(ops.size());

    auto book = std::make_unique<ob::OrderBook>(ob::bench::kBenchBook, listener);
    const auto wallStart = Clock::now();
    runFlow(*book, ops, &latencies);
    const auto wallNanos = nanosBetween(wallStart, Clock::now());

    std::printf("ops: %zu  seed: %llu  resting at end: %zu\n", ops.size(),
                static_cast<unsigned long long>(seed), book->orderCount());
    std::printf("clock read overhead (median of back-to-back now()): %lld ns\n",
                static_cast<long long>(clockOverhead()));
    std::printf("wall time incl. timing overhead: %.1f ms  (%.2f M ops/s)\n\n",
                static_cast<double>(wallNanos) / 1e6,
                static_cast<double>(ops.size()) / (static_cast<double>(wallNanos) / 1e9) / 1e6);

    std::printf("| op     |   count |  p50 ns |  p90 ns |  p99 ns | p99.9 ns |  max ns |\n");
    std::printf("|--------|--------:|--------:|--------:|--------:|---------:|--------:|\n");
    for (std::size_t i = 0; i < latencies.size(); ++i) {
        auto& v = latencies[i];
        std::sort(v.begin(), v.end());
        std::printf("| %-6s | %7zu | %7lld | %7lld | %7lld | %8lld | %7lld |\n", kOpNames[i], v.size(),
                    static_cast<long long>(percentile(v, 0.50)),
                    static_cast<long long>(percentile(v, 0.90)),
                    static_cast<long long>(percentile(v, 0.99)),
                    static_cast<long long>(percentile(v, 0.999)),
                    static_cast<long long>(v.empty() ? 0 : v.back()));
    }
    return 0;
}
