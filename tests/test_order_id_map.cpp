#include "ob/order_id_map.hpp"

#include <gtest/gtest.h>

#include <random>
#include <unordered_map>

namespace {

TEST(OrderIdMap, InsertFindErase) {
    ob::OrderIdMap<int> map(8);
    EXPECT_TRUE(map.insert(42, 7));
    ASSERT_NE(map.find(42), nullptr);
    EXPECT_EQ(*map.find(42), 7);
    EXPECT_EQ(map.find(43), nullptr);
    EXPECT_TRUE(map.erase(42));
    EXPECT_EQ(map.find(42), nullptr);
    EXPECT_FALSE(map.erase(42));
    EXPECT_EQ(map.size(), 0u);
}

TEST(OrderIdMap, RejectsDuplicatesAndOverflow) {
    ob::OrderIdMap<int> map(2);
    EXPECT_TRUE(map.insert(1, 1));
    EXPECT_FALSE(map.insert(1, 2));
    EXPECT_TRUE(map.insert(2, 2));
    EXPECT_FALSE(map.insert(3, 3));  // maxEntries reached
    EXPECT_EQ(*map.find(1), 1);
}

TEST(OrderIdMap, SlotCountIsPowerOfTwoAtLeastDouble) {
    ob::OrderIdMap<int> map(1000);
    EXPECT_GE(map.slotCount(), 2000u);
    EXPECT_EQ(map.slotCount() & (map.slotCount() - 1), 0u);
}

// Hammer the map with random inserts/erases on a small key space (lots of
// collisions and long probe runs) and compare against std::unordered_map.
// This is what catches bugs in backward-shift deletion.
TEST(OrderIdMap, MatchesStdUnorderedMapUnderRandomOps) {
    constexpr std::size_t kMax = 512;
    ob::OrderIdMap<std::uint64_t> map(kMax);
    std::unordered_map<std::uint64_t, std::uint64_t> reference;
    std::mt19937_64 rng(12345);
    std::uniform_int_distribution<std::uint64_t> key(1, 2000);

    for (int step = 0; step < 200'000; ++step) {
        const std::uint64_t k = key(rng);
        if (rng() % 2 == 0 && reference.size() < kMax) {
            const bool inserted = map.insert(k, k * 3);
            EXPECT_EQ(inserted, reference.emplace(k, k * 3).second);
        } else {
            EXPECT_EQ(map.erase(k), reference.erase(k) == 1);
        }
        ASSERT_EQ(map.size(), reference.size());
    }
    for (std::uint64_t k = 1; k <= 2000; ++k) {
        const auto it = reference.find(k);
        const std::uint64_t* found = map.find(k);
        if (it == reference.end()) {
            EXPECT_EQ(found, nullptr) << "key " << k;
        } else {
            ASSERT_NE(found, nullptr) << "key " << k;
            EXPECT_EQ(*found, it->second);
        }
    }
}

}  // namespace
