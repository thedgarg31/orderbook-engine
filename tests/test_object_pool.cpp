#include "ob/object_pool.hpp"

#include <gtest/gtest.h>

#include <set>

namespace {

struct Widget {
    int value = 0;
};

TEST(ObjectPool, HandsOutDistinctObjectsUntilExhausted) {
    ob::ObjectPool<Widget> pool(3);
    std::set<Widget*> seen;
    for (int i = 0; i < 3; ++i) {
        Widget* w = pool.allocate();
        ASSERT_NE(w, nullptr);
        EXPECT_TRUE(seen.insert(w).second);
    }
    EXPECT_EQ(pool.available(), 0u);
    EXPECT_EQ(pool.allocate(), nullptr);
}

TEST(ObjectPool, ReleasedObjectIsReused) {
    ob::ObjectPool<Widget> pool(1);
    Widget* first = pool.allocate();
    pool.release(first);
    EXPECT_EQ(pool.inUse(), 0u);
    EXPECT_EQ(pool.allocate(), first);
}

TEST(ObjectPool, FirstAllocationsAreContiguous) {
    ob::ObjectPool<Widget> pool(4);
    Widget* a = pool.allocate();
    Widget* b = pool.allocate();
    EXPECT_EQ(b, a + 1);
}

}  // namespace
