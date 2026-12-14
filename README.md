# orderbook-engine

[![CI](https://github.com/thedgarg31/orderbook-engine/actions/workflows/ci.yml/badge.svg)](https://github.com/thedgarg31/orderbook-engine/actions/workflows/ci.yml)
![C++20](https://img.shields.io/badge/C%2B%2B-20-blue)
![License: MIT](https://img.shields.io/badge/license-MIT-green)

**A single-instrument limit order book and matching engine in C++20: price-time priority, O(1) cancel, no heap allocation on the hot path, about 16 million mixed operations per second on a GitHub Actions runner.**

It handles limit (GTC / IOC / FOK), market, cancel and modify orders. It ships with a GoogleTest suite that checks the engine against a naive reference book, a Google Benchmark binary, a per-operation latency harness (p50 / p99 / p99.9), and a CSV replay tool.

## Architecture

```mermaid
flowchart LR
    IN["Order messages<br/>(API calls / CSV replay)"] --> OB

    subgraph OB["OrderBook (one thread)"]
        direction TB
        MAP["OrderIdMap<br/>open addressing<br/>id → Order*"]
        subgraph LADDER["Price ladders: PriceLevel[maxPrice - minPrice + 1]"]
            direction LR
            BIDS["bids[]<br/>bestBid ↓"]
            ASKS["asks[]<br/>bestAsk ↑"]
        end
        POOL["ObjectPool&lt;Order&gt;<br/>preallocated slots"]
        MAP -. "O(1) cancel / modify" .-> LADDER
        POOL -. "allocate / release" .-> LADDER
    end

    LADDER --> Q["Each PriceLevel:<br/>head ⇄ order ⇄ order ⇄ tail<br/>(intrusive FIFO)"]
    OB --> EV["EventListener<br/>onAccepted · onTrade · onCancelled<br/>onModified · onRejected"]
```

An incoming order first matches against the opposite side's best price, oldest order first, for as long as the prices cross. Whatever is left either rests at the tail of its own price level (GTC) or is cancelled (IOC, FOK, market). Every outcome goes to the `EventListener` synchronously.

## Design decisions

### Data structures

| Piece | Choice | Why |
|---|---|---|
| Prices | `int64` ticks | Exact arithmetic (no floating-point surprises), and a price is directly an array index. |
| Price levels | Flat array of `PriceLevel` per side, indexed by `price - minPrice` | Finding a level is a subtraction, with no tree walk and no hashing. Prices next to each other sit next to each other in memory, which is where the action is. |
| Orders at a level | Intrusive doubly-linked list (`prev`/`next` live inside `Order`) | FIFO for time priority, O(1) append at the tail and O(1) unlink from anywhere. There are no separate list nodes to allocate. |
| Order lookup | `OrderIdMap`: open addressing, linear probing, Fibonacci hashing, backward-shift deletion | O(1) cancel/modify by id. It is one flat array sized up front (load factor ≤ 0.5), so unlike `std::unordered_map` it does no per-insert allocation and has no pointer-chasing buckets. Backward-shift deletion means no tombstones piling up. |
| Best bid / ask | Cached `Price` plus a sentinel for "empty side" | O(1) to read. The sentinels (`minPrice - 1` and `maxPrice + 1`) make the "does it cross?" check a single comparison with no empty-book special case. |
| Order storage | `ObjectPool<Order>`: a preallocated `std::vector<Order>` plus a free-list stack | `allocate`/`release` are a pop and a push. No `new`/`delete` after construction. |

### Cache locality

- `Order` is 40 bytes and `PriceLevel` is 32 bytes. The levels near the top of the book (where almost all activity is) are contiguous, so walking a few ticks after a level empties stays within a handful of cache lines.
- The pool hands out slots in address order at first, so a fresh book's orders are packed together.
- Hot loops touch only the level array, the orders in the queue being matched and one id-map slot per removed order.

### Allocation strategy

All memory is allocated in the constructor: the two level arrays, the order pool and the id-map slots. After that, `addLimit`, `addMarket`, `cancel` and `modify` never call the allocator. The only allocating member function is `depth()`, which builds a snapshot `std::vector` for tools and tests. When the pool is full, a new GTC order is rejected with `PoolExhausted` instead of growing.

### Complexity

| Operation | Cost |
|---|---|
| Add a limit order that does not cross | O(1) |
| Cancel | O(1), plus a scan to the next non-empty tick if it empties the best level |
| Match | O(1) per fill. An aggressive order costs O(fills + levels it crosses) |
| Modify (reduce at same price) | O(1), and it keeps time priority |
| Modify (any other change) | Cancel + add: loses time priority, may trade |
| Best bid / ask | O(1) |
| FOK pre-check | O(ticks between best price and limit) |
| `depth(n)` | O(ticks scanned to find n non-empty levels) |

The scan after the best level empties is O(gap in ticks). For a liquid instrument the gap near the top is usually a few ticks. For a sparse book a bitmap of non-empty levels would make it O(1) amortised (see *What I'd do next*).

### Semantics worth knowing

- Trades always happen at the **resting** order's price, so an aggressive buyer at 105 against an ask at 100 pays 100.
- Event order for one incoming order: `onAccepted`, then any `onTrade`s, then `onCancelled` for an IOC / FOK / market remainder.
- Modify: same price with a smaller quantity is reduced in place and keeps its queue position. Anything else is cancel-replace and goes to the back of the queue at the new price. A quantity of 0 cancels the order.
- Ids must be non-zero (0 marks an empty slot in the id map) and unique among resting orders.

## Build, test, benchmark

Requires CMake ≥ 3.20 and a C++20 compiler (GCC 11+, Clang 14+, MSVC 19.30+). GoogleTest and Google Benchmark are fetched automatically.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j

ctest --test-dir build --output-on-failure     # unit + randomized differential tests
./build/bench_orderbook                         # throughput (Google Benchmark)
./build/latency_harness 1000000                 # per-op latency percentiles, 1M ops
./build/replay data/sample.csv                  # replay a CSV session and print the book
```

CMake options: `OB_BUILD_TESTS`, `OB_BUILD_BENCHMARKS`, `OB_BUILD_TOOLS` (all `ON` by default).

### Tests

- **Matching edge cases** ([tests/test_order_book.cpp](tests/test_order_book.cpp)): partial fills on both sides, sweeping several levels, stopping at the limit price and resting the remainder, price-over-time priority, cancel of a partially filled order, cancel from the middle of a queue, modify priority rules, IOC / FOK, market orders on an empty book, every reject reason and pool exhaustion. Every test ends with `validate()`, which walks the whole book and checks every link, cached total, best price and the id-map / pool accounting.
- **Randomized differential test** ([tests/test_randomized.cpp](tests/test_randomized.cpp)): 20,000 random operations per seed, 5 seeds, run through both the engine and a deliberately simple `std::map` + `std::list` reference book. They must produce identical trade sequences and identical final depth. Injecting a time-priority bug makes it fail immediately.
- **Data structures**: the id map is fuzzed against `std::unordered_map` with 200k random inserts and erases on a small key space, to stress backward-shift deletion.
- CI also runs the tests in Debug under AddressSanitizer + UndefinedBehaviorSanitizer.

### CSV replay format

```text
A,<id>,<B|S>,<price>,<qty>[,GTC|IOC|FOK]   add limit order
M,<id>,<B|S>,<qty>                          add market order
C,<id>                                      cancel
R,<id>,<new_price>,<new_qty>                modify (replace)
```

## Benchmark results

All figures below are copied from one CI run ([run 47331020921](https://github.com/thedgarg31/orderbook-engine/actions/runs/47331020921)):
GitHub Actions `ubuntu-latest`, **AMD EPYC 7763, 4 vCPUs**, GCC 15.2, `-O3` Release build. Shared cloud runners are noisy: between two runs I saw the same benchmark move by up to ~1.5x, so read these as orders of magnitude, not precise figures. One "item" is one book operation.

### Throughput (Google Benchmark)

| Benchmark | What it does | Time per iteration | Ops / second |
|---|---|---:|---:|
| `BM_AddCancel/0` | Rest a passive order, then cancel it (empty book) | 54.2 ns | 36.9 M |
| `BM_AddCancel/100000` | Same, with 100k other orders resting | 58.2 ns | 34.4 M |
| `BM_AddAndMatch` | Rest a sell, then a buy fully fills it (1 trade) | 73.7 ns | 27.1 M |
| `BM_SweepLevels/10` | Build 10 ask levels, sweep them with one market order | 438 ns | 25.1 M |
| `BM_SweepLevels/100` | Build 100 ask levels, sweep them with one market order | 4,193 ns | 24.1 M |
| `BM_MixedFlow/1000000` | 1M synthetic ops: 55% limit, 35% cancel, 5% market, 5% modify | 60.9 ms | **16.4 M** |

### Latency per operation (`latency_harness`, 1M-op mixed flow)

| Operation | Count | p50 | p90 | p99 | p99.9 | max |
|---|---:|---:|---:|---:|---:|---:|
| limit | 549,765 | 111 ns | 141 ns | 351 ns | 472 ns | 22.0 µs |
| market | 49,618 | 140 ns | 220 ns | 431 ns | 601 ns | 14.4 µs |
| cancel | 350,354 | 90 ns | 170 ns | 351 ns | 501 ns | 15.4 µs |
| modify | 50,263 | 110 ns | 181 ns | 380 ns | 531 ns | 9.5 µs |

Each sample wraps one call in two `steady_clock::now()` reads, which cost about 30 ns on this runner (measured by the harness), so the real work is a little cheaper than shown. The flow leaves about 139k orders resting, so these latencies include cache misses that the tight `BM_AddCancel` loop does not see. The microsecond-scale maxima are typical of a shared VM (preemption, interrupts) rather than the book itself.

For comparison, `BM_MixedFlow/1000000` ran at 8.9 M ops/s on my laptop (Intel i5-13500H, Windows 11, Clang via Zig 0.17). Windows' clock resolution is 100 ns, so I don't quote laptop latency percentiles.

## Lock-free SPSC queue and hardware effects

[`include/ob/spsc_queue.hpp`](include/ob/spsc_queue.hpp) is a single-producer / single-consumer ring buffer for putting a feed (gateway) thread in front of the matching thread:

- Power-of-two capacity, so the slot index is `counter & mask`.
- `tail_` is written only by the producer and `head_` only by the consumer. The data is published with a **release** store and read after an **acquire** load, so the consumer always sees a fully written slot.
- `head_` and `tail_` sit on separate 64-byte cache lines, and each side keeps a cached copy of the other side's index. The shared atomic is re-read only when the queue looks full or empty.
- Works with move-only types (`std::unique_ptr`) through a forwarding-reference `tryPush(U&&)`.
- Tests: FIFO order, full/empty, wrap-around, move-only types and a 2M-message two-thread stress test. CI runs them under **ThreadSanitizer** as well as ASan/UBSan.

[`bench/bench_threads.cpp`](bench/bench_threads.cpp) measures four hardware effects (median of 5 runs each). CI numbers are from [run 49319388940](https://github.com/thedgarg31/orderbook-engine/actions/runs/49319388940) (4 vCPU GitHub runner, GCC). Laptop numbers are from an Intel i5-13500H (Windows 11, Clang via Zig, `-O3`).

| Effect | What is compared | CI runner | Laptop |
|---|---|---:|---:|
| **False sharing** | Two threads each incrementing their *own* atomic counter: same cache line vs separate lines | **11.4x slower** on the same line (27.5 vs 2.4 ns per increment) | **4.9x slower** (19.3 vs 3.9 ns) |
| **Branch prediction** | `if (x >= 128) sum += x` on random vs sorted data, with a real branch forced | **7.9x slower** on random data | **10.0x slower** |
| Branch-free code | Same loop, compiler free to optimise | no difference (0.99x): the compiler removed the branch | no difference (1.04x) |
| SPSC index padding | Queue with padded vs packed head/tail (both with cached indices) | 22.4 vs 23.4 M msgs/s | 23.0 vs 33.2 M msgs/s |
| Feed → matching pipeline | One thread applying 2M ops vs feed thread → SPSC → matching thread | 11.4 vs 6.6 M ops/s | 18.1 vs 12.9 M ops/s |

What the numbers say:
- **False sharing is real and large**: two threads writing separate variables on one cache line ran 5–11x slower.
- **The compiler can make branch prediction irrelevant**: unless a branch is forced, GCC/Clang emit branchless code and data order stops mattering.
- **The queue layout comparison was inconclusive.** Padding made no consistent difference, and on the laptop the packed version was even faster. Two likely reasons: the cached indices already avoid most cross-core reads in both variants, and the threads are not pinned (the laptop mixes performance and efficiency cores), so the result depends on where the OS schedules them. A clean comparison needs core pinning, which is the next step.
- **A pipeline only helps when the feed thread has real work.** Here the ops are pre-generated, so the queue hop is pure overhead and the two-thread setup is slower. In a real system the feed thread parses network packets while the matching thread matches.

See [LEARNING.md](LEARNING.md) for the concepts behind each result.

## Limitations

- **One instrument, one matching thread.** No symbol routing. The SPSC queue lets a feed thread hand orders to the matching thread, but the book itself is single-threaded. That is deliberate, since matching engines usually pin one book to one core, but there is no gateway in front of it yet.
- **Bounded price range.** Memory is O(maxPrice - minPrice). Fine for a tick-sized equity or futures range, wasteful for an instrument with a huge price span.
- **Best-level rescan is linear in the tick gap.** Pathological for very sparse books.
- **No self-trade prevention**, no iceberg / hidden / stop orders, no auction phases.
- **Listener calls are virtual.** One indirect call per event. A template-parameter listener would let the compiler inline it.
- **Order ids may be reused** once an order is no longer resting. A real venue would reject that.
- The latency harness uses `std::chrono::steady_clock`, so every sample includes a clock read (the harness prints that cost). `rdtsc` would be finer-grained but less portable.

## What I'd do next

1. **Pin the pipeline threads.** The SPSC queue is done (see above). Next: pin the feed and matching threads to isolated cores (`pthread_setaffinity_np`, `isolcpus`), add real parsing work to the feed thread, and repeat the padding comparison under those conditions.
2. **ITCH feed parsing.** Parse NASDAQ TotalView-ITCH 5.0 binary messages (Add, Execute, Cancel, Delete, Replace) straight into book operations, to rebuild a real book from historical data and benchmark on real order flow rather than synthetic flow.
3. **Kernel bypass.** At this point the book is no longer the bottleneck: the kernel network stack costs microseconds per packet. Kernel bypass (Solarflare/AMD OpenOnload or ef_vi, DPDK, or AF_XDP) reads packets from user space and skips the syscall and copy path. With busy-polling on isolated cores and huge pages, wire-to-book latency can get into single-digit microseconds.
4. **Bitmap of non-empty levels** per side (one bit per tick, scanned with `std::countr_zero`) to make the best-price search O(1) amortised even for sparse books.
5. **Compile-time listener** (template parameter or CRTP) so event dispatch can be inlined, plus `rdtsc`-based timing.

## License

MIT. See [LICENSE](LICENSE).
