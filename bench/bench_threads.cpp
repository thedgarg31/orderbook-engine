// Hardware-effects benchmarks: false sharing, the SPSC queue, a two-thread
// feed -> matching pipeline, and branch prediction.
//
// Usage: bench_threads [scale]   (scale 1 = default sizes; use 0.1 for a quick run)
//
// Every measurement is repeated 5 times and the median is printed, because
// shared machines are noisy. Output is a Markdown table for the CI summary.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <random>
#include <thread>
#include <vector>

#include "flow_generator.hpp"
#include "ob/order_book.hpp"
#include "ob/spsc_queue.hpp"

namespace {

using Clock = std::chrono::steady_clock;

double secondsOf(const std::function<void()>& fn) {
    const auto start = Clock::now();
    fn();
    return std::chrono::duration<double>(Clock::now() - start).count();
}

double median5(const std::function<double()>& run) {
    std::vector<double> v;
    for (int i = 0; i < 5; ++i) v.push_back(run());
    std::sort(v.begin(), v.end());
    return v[2];
}

// ---------------------------------------------------------------------------
// 1. False sharing: two threads, each incrementing ITS OWN counter.
// ---------------------------------------------------------------------------
struct PackedCounters {          // a and b share one 64-byte cache line
    std::atomic<std::uint64_t> a{0};
    std::atomic<std::uint64_t> b{0};
};
struct PaddedCounters {          // a and b on different cache lines
    alignas(ob::kCacheLine) std::atomic<std::uint64_t> a{0};
    alignas(ob::kCacheLine) std::atomic<std::uint64_t> b{0};
};

template <typename Counters>
double counterSeconds(std::uint64_t iterations) {
    auto c = std::make_unique<Counters>();
    return secondsOf([&] {
        std::thread t1([&] { for (std::uint64_t i = 0; i < iterations; ++i) c->a.fetch_add(1, std::memory_order_relaxed); });
        std::thread t2([&] { for (std::uint64_t i = 0; i < iterations; ++i) c->b.fetch_add(1, std::memory_order_relaxed); });
        t1.join();
        t2.join();
    });
}

// ---------------------------------------------------------------------------
// 2. SPSC queue throughput, padded vs packed indices.
// ---------------------------------------------------------------------------
template <bool kPadded>
double queueSeconds(std::uint64_t items) {
    auto q = std::make_unique<ob::SpscQueue<std::uint64_t, 4096, kPadded>>();
    std::uint64_t sink = 0;
    const double s = secondsOf([&] {
        std::thread producer([&] {
            for (std::uint64_t i = 0; i < items;) {
                if (q->tryPush(i)) ++i;
            }
        });
        std::uint64_t got = 0;
        std::uint64_t v = 0;
        while (got < items) {
            if (q->tryPop(v)) {
                sink += v;
                ++got;
            }
        }
        producer.join();
    });
    if (sink == 42) std::puts("");   // keep `sink` alive so the loop is not optimised away
    return s;
}

// ---------------------------------------------------------------------------
// 3. Feed -> matching pipeline.
//    Single-threaded: one thread applies every op to the book.
//    Two threads: a "feed" thread pushes ops into the SPSC queue (standing in
//    for network parsing), the matching thread pops and applies them.
// ---------------------------------------------------------------------------
double singleThreadSeconds(const std::vector<ob::bench::Op>& ops) {
    ob::NullListener listener;
    auto book = std::make_unique<ob::OrderBook>(ob::bench::kBenchBook, listener);
    return secondsOf([&] {
        for (const auto& op : ops) ob::bench::apply(*book, op);
    });
}

double pipelineSeconds(const std::vector<ob::bench::Op>& ops) {
    ob::NullListener listener;
    auto book = std::make_unique<ob::OrderBook>(ob::bench::kBenchBook, listener);
    auto q = std::make_unique<ob::SpscQueue<ob::bench::Op, 4096>>();
    return secondsOf([&] {
        std::thread feed([&] {
            for (std::size_t i = 0; i < ops.size();) {
                if (q->tryPush(ops[i])) ++i;
            }
        });
        ob::bench::Op op{};
        for (std::size_t done = 0; done < ops.size();) {
            if (q->tryPop(op)) {
                ob::bench::apply(*book, op);
                ++done;
            }
        }
        feed.join();
    });
}

// ---------------------------------------------------------------------------
// 4. Branch prediction: the same loop over the same numbers, sorted vs random.
//
// With optimisations on, GCC and Clang usually turn `if (x >= 128) sum += x`
// into branchless code (a conditional move or SIMD compare-and-mask), so the
// order of the data stops mattering. The "forced branch" variant puts an empty
// asm statement inside the if: the compiler must keep a real jump, and the CPU
// has to predict it.
// ---------------------------------------------------------------------------
template <bool kForceBranch>
double branchSeconds(const std::vector<int>& data, std::int64_t& result) {
    return secondsOf([&] {
        std::int64_t sum = 0;
        for (int rep = 0; rep < 10; ++rep) {
            for (int x : data) {
                if (x >= 128) {   // taken ~50% of the time on random data
                    sum += x;
#if defined(__GNUC__) || defined(__clang__)
                    if constexpr (kForceBranch) asm volatile("" : "+r"(sum));
#endif
                }
            }
        }
        result = sum;
    });
}

}  // namespace

int main(int argc, char** argv) {
    const double scale = argc > 1 ? std::atof(argv[1]) : 1.0;
    const auto counterIters = static_cast<std::uint64_t>(50'000'000 * scale);
    const auto queueItems = static_cast<std::uint64_t>(50'000'000 * scale);
    const auto flowOps = static_cast<std::size_t>(2'000'000 * scale);
    const auto branchN = static_cast<std::size_t>(10'000'000 * scale);

    std::printf("hardware threads: %u\n\n", std::thread::hardware_concurrency());

    // 1
    const double packed = median5([&] { return counterSeconds<PackedCounters>(counterIters); });
    const double padded = median5([&] { return counterSeconds<PaddedCounters>(counterIters); });
    std::printf("### False sharing (2 threads x %llu relaxed increments each)\n\n",
                static_cast<unsigned long long>(counterIters));
    std::printf("| Layout | Time | ns per increment |\n|---|---:|---:|\n");
    std::printf("| Same cache line | %.1f ms | %.2f |\n", packed * 1e3, packed * 1e9 / static_cast<double>(counterIters));
    std::printf("| Separate cache lines | %.1f ms | %.2f |\n", padded * 1e3, padded * 1e9 / static_cast<double>(counterIters));
    std::printf("\nSlowdown from false sharing: **%.1fx**\n\n", packed / padded);

    // 2
    const double qPacked = median5([&] { return queueSeconds<false>(queueItems); });
    const double qPadded = median5([&] { return queueSeconds<true>(queueItems); });
    std::printf("### SPSC queue (%llu uint64 messages, 2 threads)\n\n", static_cast<unsigned long long>(queueItems));
    std::printf("| Index layout | M msgs/s | ns per msg |\n|---|---:|---:|\n");
    std::printf("| Packed (false sharing) | %.1f | %.2f |\n", static_cast<double>(queueItems) / qPacked / 1e6, qPacked * 1e9 / static_cast<double>(queueItems));
    std::printf("| Padded + cached indices | %.1f | %.2f |\n", static_cast<double>(queueItems) / qPadded / 1e6, qPadded * 1e9 / static_cast<double>(queueItems));
    std::printf("\nSpeed-up from padding: **%.1fx**\n\n", qPacked / qPadded);

    // 3
    const auto ops = ob::bench::generateFlow({.count = flowOps, .seed = 42});
    singleThreadSeconds(ops);   // warm-up
    const double single = median5([&] { return singleThreadSeconds(ops); });
    const double pipe = median5([&] { return pipelineSeconds(ops); });
    std::printf("### Feed -> matching pipeline (%zu mixed ops)\n\n", ops.size());
    std::printf("| Setup | M ops/s |\n|---|---:|\n");
    std::printf("| One thread applies ops directly | %.1f |\n", static_cast<double>(ops.size()) / single / 1e6);
    std::printf("| Feed thread -> SPSC queue -> matching thread | %.1f |\n\n", static_cast<double>(ops.size()) / pipe / 1e6);

    // 4
    std::vector<int> data(branchN);
    std::mt19937 rng(1);
    std::uniform_int_distribution<int> dist(0, 255);
    for (auto& x : data) x = dist(rng);
    std::int64_t r1 = 0;
    std::int64_t r2 = 0;
    std::int64_t r3 = 0;
    std::int64_t r4 = 0;
    const double freeRandom = median5([&] { return branchSeconds<false>(data, r1); });
    const double forcedRandom = median5([&] { return branchSeconds<true>(data, r2); });
    std::sort(data.begin(), data.end());
    const double freeSorted = median5([&] { return branchSeconds<false>(data, r3); });
    const double forcedSorted = median5([&] { return branchSeconds<true>(data, r4); });
    std::printf("### Branch prediction (`if (x >= 128) sum += x` over %zu values, x10)\n\n", data.size());
    std::printf("| Code | Random order | Sorted | Random / sorted |\n|---|---:|---:|---:|\n");
    std::printf("| Compiler free to go branchless | %.1f ms | %.1f ms | %.2fx |\n", freeRandom * 1e3, freeSorted * 1e3, freeRandom / freeSorted);
    std::printf("| Forced real branch | %.1f ms | %.1f ms | **%.2fx** |\n", forcedRandom * 1e3, forcedSorted * 1e3, forcedRandom / forcedSorted);
    const bool same = r1 == r2 && r2 == r3 && r3 == r4;
    std::printf("\nAll four variants computed the same sum: %s\n", same ? "yes" : "NO");
    return same ? 0 : 1;
}
