#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

namespace ob {

// Size of the unit the CPU moves between cores' caches. 64 bytes on x86-64 and
// most ARM cores. (std::hardware_destructive_interference_size exists in C++17
// but compilers warn that its value can differ between builds, so we fix it.)
inline constexpr std::size_t kCacheLine = 64;

// Bounded lock-free queue for exactly ONE producer thread and ONE consumer
// thread (single-producer / single-consumer).
//
// How it works
//   * A ring buffer of Capacity slots (a power of two, so `index & mask`
//     replaces the slower `index % Capacity`).
//   * `tail_` counts pushes and is written only by the producer.
//     `head_` counts pops and is written only by the consumer.
//     Both only ever grow; the slot is `counter & mask`.
//   * Empty when head == tail. Full when tail - head == Capacity.
//
// Memory ordering (the part interviewers ask about)
//   * Producer: write the slot, THEN tail_.store(release).
//     Consumer: tail_.load(acquire), THEN read the slot.
//     The release/acquire pair guarantees that a consumer that sees the new
//     tail also sees the slot contents written before it.
//   * The same pairing on head_ tells the producer a slot is free to reuse.
//   * Each thread reads its OWN counter with relaxed order: nobody else writes it.
//
// Avoiding false sharing (when kPadded is true, the default)
//   * head_ and tail_ live on different cache lines. Otherwise every push would
//     invalidate the consumer's cache line and every pop the producer's, even
//     though they write different variables.
//   * Each side also keeps a cached copy of the OTHER side's counter on its own
//     line, and only re-reads the shared atomic when the cached value says the
//     queue looks full (producer) or empty (consumer). That removes most
//     cross-core traffic.
//   * kPadded = false packs everything together. It exists only so the
//     benchmark can measure what false sharing costs.
template <typename T, std::size_t Capacity, bool kPadded = true>
class SpscQueue {
    static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0,
                  "Capacity must be a power of two");
    static_assert(std::is_default_constructible_v<T>, "slots are default-constructed up front");
    static_assert(std::is_nothrow_move_assignable_v<T>, "push/pop move elements in and out");

    static constexpr std::size_t kMask = Capacity - 1;
    static constexpr std::size_t kAlign = kPadded ? kCacheLine : alignof(std::atomic<std::size_t>);

public:
    SpscQueue() : slots_(std::make_unique<T[]>(Capacity)) {}

    // A queue shared between two threads must never be copied or moved.
    SpscQueue(const SpscQueue&) = delete;
    SpscQueue& operator=(const SpscQueue&) = delete;

    // Producer thread only. Returns false if the queue is full.
    // Taking `U&&` (a forwarding reference) lets one function copy lvalues and
    // move rvalues: push(x) copies, push(std::move(x)) moves.
    template <typename U>
    bool tryPush(U&& value) noexcept(std::is_nothrow_assignable_v<T&, U&&>) {
        const std::size_t tail = tail_.value.load(std::memory_order_relaxed);
        if (tail - producerCachedHead_.value == Capacity) {
            // Looks full: refresh our view of the consumer's progress.
            producerCachedHead_.value = head_.value.load(std::memory_order_acquire);
            if (tail - producerCachedHead_.value == Capacity) {
                return false;
            }
        }
        slots_[tail & kMask] = std::forward<U>(value);
        tail_.value.store(tail + 1, std::memory_order_release);
        return true;
    }

    // Consumer thread only. Returns false if the queue is empty.
    bool tryPop(T& out) noexcept {
        const std::size_t head = head_.value.load(std::memory_order_relaxed);
        if (head == consumerCachedTail_.value) {
            // Looks empty: refresh our view of the producer's progress.
            consumerCachedTail_.value = tail_.value.load(std::memory_order_acquire);
            if (head == consumerCachedTail_.value) {
                return false;
            }
        }
        out = std::move(slots_[head & kMask]);
        head_.value.store(head + 1, std::memory_order_release);
        return true;
    }

    // Approximate when called while the other thread is running.
    [[nodiscard]] std::size_t size() const noexcept {
        return tail_.value.load(std::memory_order_acquire) - head_.value.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool empty() const noexcept { return size() == 0; }
    [[nodiscard]] static constexpr std::size_t capacity() noexcept { return Capacity; }

private:
    template <typename V>
    struct alignas(kAlign) Aligned {
        V value{};
    };

    // Written by the consumer.
    Aligned<std::atomic<std::size_t>> head_;
    // Producer-private copy of head_ (lives with the producer's data).
    Aligned<std::size_t> producerCachedHead_;
    // Written by the producer.
    Aligned<std::atomic<std::size_t>> tail_;
    // Consumer-private copy of tail_.
    Aligned<std::size_t> consumerCachedTail_;

    std::unique_ptr<T[]> slots_;
};

}  // namespace ob
