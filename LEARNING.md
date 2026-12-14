# LEARNING.md: the C++ and hardware ideas in this repository

This file explains the concepts behind the engine and the SPSC queue, each
linked to the exact code that uses it. Every section ends with interview
questions. Low-latency / HFT interviews ask about all of these.

Suggested order: 1 → 2 → 3 → 4 (single-threaded C++), then 5 → 6 → 7
(concurrency and hardware).

---

## 1. RAII: resources tied to object lifetime

**Idea.** A resource (memory, a file, a lock) is acquired in a constructor and
released in the destructor. When the object goes out of scope, the resource is
freed automatically, even if an exception is thrown.

**In this repo**
- `OrderBook` allocates all its memory in the constructor (`bids_`, `asks_`,
  `pool_`, `orders_`) and never calls `delete`: the `std::vector`s free
  everything when the book is destroyed.
- `SpscQueue` owns its slots through `std::unique_ptr<T[]>` (`spsc_queue.hpp`).
- The benchmarks create books with `std::make_unique<OrderBook>(...)`.

**Rule of zero / three / five.** If a class manages a resource directly, it
needs a destructor, copy constructor, copy assignment, move constructor and
move assignment (the rule of five). Better: hold resources in members that
already manage themselves (`vector`, `unique_ptr`), and write none of them
(the rule of zero).

**Deleted copies.** `OrderBook(const OrderBook&) = delete;` A book holds a
reference to its listener and pointers into its own pool. A copy would share
or dangle those pointers, so copying is forbidden at compile time.

**Interview questions**
- What is RAII? Why is it better than `new`/`delete` pairs?
- What is the rule of five? When do you need it?
- Why are `OrderBook` and `SpscQueue` non-copyable?

---

## 2. Move semantics

**lvalue vs rvalue.** An lvalue has a name and an address (`x`). An rvalue is
a temporary (`f()`, `x + 1`) or something you have given up (`std::move(x)`).

**Moving** transfers the internals (for example a heap pointer) instead of
copying them, and leaves the source valid but empty. `std::move` does not move
anything: it is just a cast to an rvalue reference, which allows a move to
happen.

**In this repo**
- `SpscQueue::tryPush(U&& value)` is a **forwarding reference** (a template
  `U&&`). `std::forward<U>(value)` copies when you pass an lvalue and moves when
  you pass an rvalue: one function, both behaviours.
- `tryPop` does `out = std::move(slots_[i])`. The test
  `SpscQueue.HoldsMoveOnlyTypes` pushes a `std::unique_ptr`, which cannot be
  copied, and checks that ownership really moved (`p == nullptr` afterwards).
- `static_assert(std::is_nothrow_move_assignable_v<T>)`: a move that can throw
  halfway would leave the queue in a broken state.

**Interview questions**
- What does `std::move` actually do?
- What is the state of a moved-from object?
- Difference between `T&&` in a normal function and `U&&` in a template?
- Why should move constructors be `noexcept`? (Hint: `std::vector` growth.)

---

## 3. Templates and compile-time programming

**In this repo**
- `ObjectPool<T>`, `OrderIdMap<V>`: one implementation for any type, with no
  virtual calls and no `void*`.
- `SpscQueue<T, Capacity, kPadded>`: `Capacity` is a compile-time constant, so
  `index & (Capacity - 1)` compiles to a single AND instruction.
  `static_assert` rejects a capacity that is not a power of two **at compile
  time**.
- `kPadded` is a `bool` template parameter: the same code is compiled in two
  layouts, which lets the benchmark measure false sharing with nothing else
  changed.
- `if constexpr` in `bench_threads.cpp` removes the branch-forcing asm from the
  other variant at compile time.

**Templates vs virtual functions.** `EventListener` uses virtual functions,
which cost one indirect call per event that cannot be inlined. A template
listener (`OrderBook<Listener>`) or CRTP would let the compiler inline the
callback. That is listed in the README's *What I'd do next*.

**Interview questions**
- When would you choose templates over virtual functions, and what does each cost?
- What is CRTP?
- Why does `Capacity` being a power of two matter?
- What is `if constexpr`, and how is it different from a normal `if`?

---

## 4. Memory layout and cache locality

**Cache basics.** RAM is ~100 ns away. L1 cache is ~1 ns. Data moves in
**64-byte cache lines**. Code that touches memory sequentially and densely is
fast; code that chases pointers around the heap is slow.

**In this repo**
- Price levels are a **flat array** indexed by `price − minPrice`. Neighbouring
  prices are neighbouring in memory, and there is no tree to walk.
- Orders live in a **preallocated pool**: no `malloc` on the hot path, and
  fresh orders are packed together.
- The **intrusive list** keeps `prev`/`next` inside `Order`, so there are no
  separate list nodes to allocate or chase.
- The id map uses **open addressing**: one flat array, with no bucket linked
  lists like `std::unordered_map`.

**Interview questions**
- Why is `std::map` (red-black tree) slower than a flat array here, even though
  both are "fast"?
- Why avoid heap allocation on the hot path?
- What is an intrusive container?

---

## 5. The C++ memory model and atomics

**The problem.** Compilers and CPUs reorder memory operations for speed. In one
thread you cannot tell. Across threads you can: another thread may see writes
in a different order than you made them.

**`std::atomic`** makes single reads and writes indivisible and lets you choose
an ordering:

| Order | Guarantee | Used for |
|---|---|---|
| `relaxed` | Atomic, but no ordering with other memory | Counters (the false-sharing benchmark); reading your own index in the queue |
| `release` (on a store) | Everything written before it is visible to a thread that acquires the same variable | Publishing "the slot is filled" |
| `acquire` (on a load) | Everything after it sees what was released | Consuming "the slot is filled" |
| `seq_cst` (default) | One global order for all seq_cst operations | Simple but slower; not needed here |

**In `SpscQueue`**
```
producer: slots_[t] = value;                 // 1. write data
          tail_.store(t + 1, release);       // 2. publish
consumer: if (tail_.load(acquire) > h)       // 3. see publication
              out = slots_[h];               // 4. guaranteed to see 1.
```
Without release/acquire, the consumer could see the new tail and still read an
old slot value.

**Data race = undefined behaviour.** Two threads touching the same non-atomic
variable, with at least one writing, is UB. CI runs the queue tests under
**ThreadSanitizer**, which detects such races at runtime.

**Lock-free vs wait-free.** Lock-free: some thread always makes progress, and
no thread can block the others by holding a lock. Our SPSC queue is also
wait-free for each side: every `tryPush`/`tryPop` finishes in a bounded number
of steps.

**Interview questions**
- What can go wrong if the producer uses `relaxed` for the tail store?
- Why can each side read its *own* index with `relaxed`?
- What is a data race, and why is it UB rather than "just a wrong value"?
- Why is SPSC much simpler than MPMC? (No CAS loops: each index has one writer.)
- What does `std::atomic<T>::is_lock_free()` tell you?

---

## 6. False sharing

**Idea.** Two threads write *different* variables that happen to share one
64-byte cache line. Each write invalidates the other core's copy of the line,
so the line bounces between cores (cache-coherence traffic, MESI protocol)
even though the threads share no data.

**Measured here** (`bench_threads`, "False sharing" table): two threads
incrementing their own counter, first on the same line, then `alignas(64)`
apart. On the CI runner the same-line version was **11.4x slower**; on the
laptop it was **4.9x slower** (README has the full table).

**Fixes used in `SpscQueue`**
- `alignas(64)` on `head_` and `tail_` (the `Aligned<>` wrapper).
- Cached copies of the other side's index (`producerCachedHead_`,
  `consumerCachedTail_`), so most operations touch only the thread's own lines.
- The `kPadded = false` variant packs everything together. **Honest result:**
  in the queue benchmark padding made no consistent difference (and the packed
  version was faster on the laptop). The cached indices already avoid most
  cross-core reads, and unpinned threads make the timing depend on scheduling.
  Lesson: **measure, don't assume**. A textbook optimisation can be invisible
  once another one is already in place.

**Interview questions**
- Explain false sharing to someone who knows only single-threaded code.
- How would you detect it in production? (`perf c2c`, HITM events.)
- Why does `alignas(64)` fix it? What does it cost? (Memory.)

---

## 7. Branch prediction

**Idea.** CPUs guess the outcome of each branch and run ahead. A wrong guess
throws away ~15–20 cycles of work. Predictable branches are nearly free;
random ones are expensive.

**Measured here** (`bench_threads`, "Branch prediction" table): the same
`if (x >= 128) sum += x` loop on random data vs sorted data.
- **Compiler free to optimise**: GCC/Clang turn the `if` into branchless code
  (conditional move or SIMD), so sorted vs random makes no difference.
- **Forced real branch** (an empty `asm volatile` inside the `if` stops that):
  random data was **7.9x slower** than sorted on CI and **10x slower** on the
  laptop, because the predictor is wrong about half the time.

**Lessons**
- Make hot branches predictable, or remove them (branchless code, lookup tables).
- `[[likely]]` / `[[unlikely]]` (C++20) hint the code layout. They do not
  change the CPU's predictor.
- Always measure: the compiler may already have removed the branch.

**Interview questions**
- Why is processing a sorted array faster in the classic example?
- What is a conditional move? When is it worse than a branch?
- What do `[[likely]]`/`[[unlikely]]` actually change?

---

## 8. The feed → matching pipeline: an honest result

`bench_threads` also compares (a) one thread applying ops to the book directly
with (b) a feed thread pushing ops through the SPSC queue to a matching thread.
In this benchmark the feed thread does **no real work** (the ops are
pre-generated), so (b) can only add the queue's cost, and it does come out
slower: 6.6 vs 11.4 M ops/s on CI.

The point of a pipeline in a real system is to **overlap** work: the feed
thread parses network packets while the matching thread matches. You only
gain when the feed work is substantial and each thread has its own core
(pinned with `pthread_setaffinity_np`, isolated with `isolcpus`).

**Interview question.** When does adding a thread make a system *slower*?

---

## Further reading

- *C++ Concurrency in Action*, Anthony Williams: atomics and the memory model.
- Ulrich Drepper, *What Every Programmer Should Know About Memory*: caches.
- CppCon 2017, Carl Cook, *When a Microsecond Is an Eternity*: low-latency C++.
- learncpp.com: move semantics, templates, RAII.
