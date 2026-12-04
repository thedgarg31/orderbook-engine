// Throughput benchmarks (Google Benchmark). Each benchmark reports
// items_per_second, where one item is one book operation.

#include <benchmark/benchmark.h>

#include <memory>

#include "flow_generator.hpp"
#include "ob/order_book.hpp"

namespace {

using namespace ob;

constexpr BookConfig kConfig = bench::kBenchBook;
constexpr Price kMid = 50'000;

// Fill the book with `count` passive orders spread over 50 ticks per side.
void prefill(OrderBook& book, int count, OrderId& nextId) {
    for (int i = 0; i < count; ++i) {
        const Side side = i % 2 == 0 ? Side::Buy : Side::Sell;
        const Price offset = 1 + (i / 2) % 50;
        book.addLimit(nextId++, side, side == Side::Buy ? kMid - offset : kMid + offset, 10);
    }
}

// Rest a passive order, then cancel it: the two most common messages a venue sees.
void BM_AddCancel(benchmark::State& state) {
    NullListener listener;
    auto book = std::make_unique<OrderBook>(kConfig, listener);
    OrderId nextId = 1;
    prefill(*book, static_cast<int>(state.range(0)), nextId);

    for (auto _ : state) {
        const OrderId id = nextId++;
        book->addLimit(id, Side::Buy, kMid - 10, 10);
        book->cancel(id);
    }
    state.SetItemsProcessed(state.iterations() * 2);
}
BENCHMARK(BM_AddCancel)->Arg(0)->Arg(10'000)->Arg(100'000);

// One resting sell, then one buy that fully fills it: a single trade.
void BM_AddAndMatch(benchmark::State& state) {
    NullListener listener;
    auto book = std::make_unique<OrderBook>(kConfig, listener);
    OrderId nextId = 1;

    for (auto _ : state) {
        book->addLimit(nextId++, Side::Sell, kMid, 10);
        book->addLimit(nextId++, Side::Buy, kMid, 10);
    }
    state.SetItemsProcessed(state.iterations() * 2);
}
BENCHMARK(BM_AddAndMatch);

// Build `levels` ask levels, then sweep them all with one market order.
void BM_SweepLevels(benchmark::State& state) {
    NullListener listener;
    auto book = std::make_unique<OrderBook>(kConfig, listener);
    OrderId nextId = 1;
    const auto levels = static_cast<int>(state.range(0));

    for (auto _ : state) {
        for (int i = 0; i < levels; ++i) {
            book->addLimit(nextId++, Side::Sell, kMid + i, 10);
        }
        book->addMarket(nextId++, Side::Buy, static_cast<Quantity>(levels * 10));
    }
    state.SetItemsProcessed(state.iterations() * (levels + 1));
}
BENCHMARK(BM_SweepLevels)->Arg(1)->Arg(10)->Arg(100);

// Replay a synthetic mixed flow (limits, cancels, modifies, market orders).
void BM_MixedFlow(benchmark::State& state) {
    const auto ops = bench::generateFlow({.count = static_cast<std::size_t>(state.range(0))});
    NullListener listener;

    for (auto _ : state) {
        state.PauseTiming();
        auto book = std::make_unique<OrderBook>(kConfig, listener);
        state.ResumeTiming();

        for (const auto& op : ops) {
            bench::apply(*book, op);
        }
        benchmark::DoNotOptimize(book->orderCount());

        state.PauseTiming();
        book.reset();  // free outside the timed region
        state.ResumeTiming();
    }
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(ops.size()));
}
BENCHMARK(BM_MixedFlow)->Arg(1'000'000)->Unit(benchmark::kMillisecond);

}  // namespace

BENCHMARK_MAIN();
