#include "ob/spsc_queue.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <thread>

namespace {

TEST(SpscQueue, EmptyQueuePopsNothing) {
    ob::SpscQueue<int, 4> q;
    int out = -1;
    EXPECT_TRUE(q.empty());
    EXPECT_FALSE(q.tryPop(out));
    EXPECT_EQ(out, -1);
}

TEST(SpscQueue, FifoOrderAndFullDetection) {
    ob::SpscQueue<int, 4> q;
    for (int i = 0; i < 4; ++i) EXPECT_TRUE(q.tryPush(i));
    EXPECT_FALSE(q.tryPush(99));            // full
    EXPECT_EQ(q.size(), 4u);
    int out = 0;
    for (int i = 0; i < 4; ++i) {
        ASSERT_TRUE(q.tryPop(out));
        EXPECT_EQ(out, i);
    }
    EXPECT_FALSE(q.tryPop(out));
}

TEST(SpscQueue, WrapsAroundManyTimes) {
    ob::SpscQueue<std::uint64_t, 8> q;
    std::uint64_t next = 0;
    std::uint64_t expected = 0;
    for (int round = 0; round < 1000; ++round) {
        for (int i = 0; i < 5; ++i) ASSERT_TRUE(q.tryPush(next++));
        std::uint64_t out = 0;
        for (int i = 0; i < 5; ++i) {
            ASSERT_TRUE(q.tryPop(out));
            ASSERT_EQ(out, expected++);
        }
    }
    EXPECT_TRUE(q.empty());
}

TEST(SpscQueue, HoldsMoveOnlyTypes) {
    // std::unique_ptr cannot be copied, only moved: push must move it in and
    // pop must move it out, leaving no second owner behind.
    ob::SpscQueue<std::unique_ptr<int>, 4> q;
    auto p = std::make_unique<int>(42);
    ASSERT_TRUE(q.tryPush(std::move(p)));
    EXPECT_EQ(p, nullptr);                  // ownership moved into the queue
    std::unique_ptr<int> out;
    ASSERT_TRUE(q.tryPop(out));
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(*out, 42);
}

TEST(SpscQueue, PaddedLayoutPutsCountersOnSeparateCacheLines) {
    using Padded = ob::SpscQueue<int, 4, true>;
    using Packed = ob::SpscQueue<int, 4, false>;
    EXPECT_GE(sizeof(Padded), 4 * ob::kCacheLine);
    EXPECT_LT(sizeof(Packed), 2 * ob::kCacheLine);
}

template <bool kPadded>
void twoThreadStress() {
    // The producer sends 0..N-1; the consumer must see every value exactly
    // once, in order. Run under ThreadSanitizer in CI to catch data races.
    constexpr std::uint64_t kCount = 2'000'000;
    ob::SpscQueue<std::uint64_t, 1024, kPadded> q;
    std::thread producer([&] {
        for (std::uint64_t i = 0; i < kCount;) {
            if (q.tryPush(i)) ++i;
        }
    });
    std::uint64_t expected = 0;
    std::uint64_t sum = 0;
    while (expected < kCount) {
        std::uint64_t v = 0;
        if (q.tryPop(v)) {
            ASSERT_EQ(v, expected);
            sum += v;
            ++expected;
        }
    }
    producer.join();
    EXPECT_EQ(sum, kCount * (kCount - 1) / 2);
    EXPECT_TRUE(q.empty());
}

TEST(SpscQueue, TwoThreadsPadded) { twoThreadStress<true>(); }
TEST(SpscQueue, TwoThreadsPacked) { twoThreadStress<false>(); }

}  // namespace
