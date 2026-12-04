#include "ob/order_book.hpp"

#include <gtest/gtest.h>

#include "recording_listener.hpp"

namespace {

using ob::LevelInfo;
using ob::OrderBook;
using ob::RejectReason;
using ob::Side;
using ob::TimeInForce;
using ob::Trade;
using ob::testing::RecordingListener;

class OrderBookTest : public ::testing::Test {
protected:
    // Small price range keeps validate() cheap.
    static constexpr ob::BookConfig kConfig{.minPrice = 1, .maxPrice = 1'000, .maxOrders = 64};

    void TearDown() override { EXPECT_EQ(book.validate(), ""); }

    void expectTrade(std::size_t index, ob::OrderId aggressor, ob::OrderId resting, ob::Price price,
                     ob::Quantity quantity) {
        ASSERT_LT(index, events.trades.size());
        const Trade& t = events.trades[index];
        EXPECT_EQ(t.aggressorId, aggressor) << "trade " << index;
        EXPECT_EQ(t.restingId, resting) << "trade " << index;
        EXPECT_EQ(t.price, price) << "trade " << index;
        EXPECT_EQ(t.quantity, quantity) << "trade " << index;
    }

    RecordingListener events;
    OrderBook book{kConfig, events};
};

// --- Resting and best prices ----------------------------------------------

TEST_F(OrderBookTest, EmptyBookHasNoBestPrices) {
    EXPECT_FALSE(book.bestBid().has_value());
    EXPECT_FALSE(book.bestAsk().has_value());
    EXPECT_EQ(book.orderCount(), 0u);
}

TEST_F(OrderBookTest, NonCrossingOrdersRest) {
    EXPECT_TRUE(book.addLimit(1, Side::Buy, 100, 10));
    EXPECT_TRUE(book.addLimit(2, Side::Sell, 105, 5));
    EXPECT_EQ(book.bestBid(), 100);
    EXPECT_EQ(book.bestAsk(), 105);
    EXPECT_EQ(book.orderCount(), 2u);
    EXPECT_TRUE(events.trades.empty());
    EXPECT_EQ(events.accepted, (std::vector<ob::OrderId>{1, 2}));
}

TEST_F(OrderBookTest, BestPricesTrackImprovements) {
    book.addLimit(1, Side::Buy, 100, 1);
    book.addLimit(2, Side::Buy, 102, 1);
    book.addLimit(3, Side::Buy, 101, 1);
    book.addLimit(4, Side::Sell, 110, 1);
    book.addLimit(5, Side::Sell, 108, 1);
    EXPECT_EQ(book.bestBid(), 102);
    EXPECT_EQ(book.bestAsk(), 108);
}

TEST_F(OrderBookTest, LevelsAggregateQuantityAndCount) {
    book.addLimit(1, Side::Buy, 100, 10);
    book.addLimit(2, Side::Buy, 100, 15);
    book.addLimit(3, Side::Buy, 99, 7);
    EXPECT_EQ(book.volumeAt(Side::Buy, 100), 25u);
    EXPECT_EQ(book.depth(Side::Buy, 10),
              (std::vector<LevelInfo>{{100, 25, 2}, {99, 7, 1}}));
}

// --- Matching ---------------------------------------------------------------

TEST_F(OrderBookTest, FullFillAtSinglePrice) {
    book.addLimit(1, Side::Sell, 100, 10);
    book.addLimit(2, Side::Buy, 100, 10);
    ASSERT_EQ(events.trades.size(), 1u);
    expectTrade(0, 2, 1, 100, 10);
    EXPECT_EQ(book.orderCount(), 0u);
    EXPECT_FALSE(book.bestAsk().has_value());
    EXPECT_FALSE(book.bestBid().has_value());
}

TEST_F(OrderBookTest, TradesAtRestingPriceNotAggressorPrice) {
    book.addLimit(1, Side::Sell, 100, 10);
    book.addLimit(2, Side::Buy, 105, 10);  // willing to pay 105, gets 100
    expectTrade(0, 2, 1, 100, 10);
}

TEST_F(OrderBookTest, PartialFillAggressorRestsRemainder) {
    book.addLimit(1, Side::Sell, 100, 4);
    book.addLimit(2, Side::Buy, 100, 10);
    expectTrade(0, 2, 1, 100, 4);
    EXPECT_FALSE(book.bestAsk().has_value());
    EXPECT_EQ(book.bestBid(), 100);
    EXPECT_EQ(book.volumeAt(Side::Buy, 100), 6u);
}

TEST_F(OrderBookTest, PartialFillRestingOrderKeepsQueuePosition) {
    book.addLimit(1, Side::Sell, 100, 10);
    book.addLimit(2, Side::Sell, 100, 10);
    book.addLimit(3, Side::Buy, 100, 4);   // takes 4 from order 1
    book.addLimit(4, Side::Buy, 100, 8);   // remaining 6 from order 1, then 2 from order 2
    ASSERT_EQ(events.trades.size(), 3u);
    expectTrade(0, 3, 1, 100, 4);
    expectTrade(1, 4, 1, 100, 6);
    expectTrade(2, 4, 2, 100, 2);
    EXPECT_FALSE(book.contains(1));
    EXPECT_EQ(book.volumeAt(Side::Sell, 100), 8u);
}

TEST_F(OrderBookTest, TimePriorityWithinLevel) {
    book.addLimit(1, Side::Buy, 100, 5);
    book.addLimit(2, Side::Buy, 100, 5);
    book.addLimit(3, Side::Buy, 100, 5);
    book.addLimit(4, Side::Sell, 100, 12);
    ASSERT_EQ(events.trades.size(), 3u);
    expectTrade(0, 4, 1, 100, 5);
    expectTrade(1, 4, 2, 100, 5);
    expectTrade(2, 4, 3, 100, 2);
}

TEST_F(OrderBookTest, PricePriorityBeatsTimePriority) {
    book.addLimit(1, Side::Sell, 101, 5);  // older but worse price
    book.addLimit(2, Side::Sell, 100, 5);
    book.addLimit(3, Side::Buy, 101, 5);
    expectTrade(0, 3, 2, 100, 5);
    EXPECT_TRUE(book.contains(1));
}

TEST_F(OrderBookTest, SweepsMultipleLevels) {
    book.addLimit(1, Side::Sell, 100, 5);
    book.addLimit(2, Side::Sell, 101, 5);
    book.addLimit(3, Side::Sell, 103, 5);
    book.addLimit(4, Side::Buy, 103, 12);
    ASSERT_EQ(events.trades.size(), 3u);
    expectTrade(0, 4, 1, 100, 5);
    expectTrade(1, 4, 2, 101, 5);
    expectTrade(2, 4, 3, 103, 2);
    EXPECT_EQ(book.bestAsk(), 103);
    EXPECT_EQ(book.volumeAt(Side::Sell, 103), 3u);
}

TEST_F(OrderBookTest, SweepStopsAtLimitAndRestsRemainder) {
    book.addLimit(1, Side::Sell, 100, 5);
    book.addLimit(2, Side::Sell, 102, 5);
    book.addLimit(3, Side::Buy, 101, 8);
    ASSERT_EQ(events.trades.size(), 1u);
    expectTrade(0, 3, 1, 100, 5);
    EXPECT_EQ(book.bestBid(), 101);
    EXPECT_EQ(book.volumeAt(Side::Buy, 101), 3u);
    EXPECT_EQ(book.bestAsk(), 102);
}

TEST_F(OrderBookTest, SellAggressorSweepsBidsDownward) {
    book.addLimit(1, Side::Buy, 100, 3);
    book.addLimit(2, Side::Buy, 98, 3);
    book.addLimit(3, Side::Sell, 98, 5);
    expectTrade(0, 3, 1, 100, 3);
    expectTrade(1, 3, 2, 98, 2);
    EXPECT_EQ(book.bestBid(), 98);
}

// --- Market orders ----------------------------------------------------------

TEST_F(OrderBookTest, MarketOrderSweepsAndNeverRests) {
    book.addLimit(1, Side::Sell, 100, 5);
    book.addLimit(2, Side::Sell, 900, 5);
    EXPECT_TRUE(book.addMarket(3, Side::Buy, 7));
    expectTrade(0, 3, 1, 100, 5);
    expectTrade(1, 3, 2, 900, 2);
    EXPECT_FALSE(book.contains(3));
    EXPECT_FALSE(book.bestBid().has_value());
}

TEST_F(OrderBookTest, MarketOrderRemainderIsCancelled) {
    book.addLimit(1, Side::Buy, 100, 5);
    book.addMarket(2, Side::Sell, 8);
    expectTrade(0, 2, 1, 100, 5);
    ASSERT_EQ(events.cancelled.size(), 1u);
    EXPECT_EQ(events.cancelled[0], (std::pair<ob::OrderId, ob::Quantity>{2, 3}));
}

TEST_F(OrderBookTest, MarketOrderOnEmptyBookIsCancelled) {
    EXPECT_TRUE(book.addMarket(1, Side::Buy, 10));
    EXPECT_TRUE(events.trades.empty());
    ASSERT_EQ(events.cancelled.size(), 1u);
    EXPECT_EQ(events.cancelled[0].second, 10u);
}

// --- Cancel -----------------------------------------------------------------

TEST_F(OrderBookTest, CancelRemovesOrder) {
    book.addLimit(1, Side::Buy, 100, 10);
    EXPECT_TRUE(book.cancel(1));
    EXPECT_FALSE(book.contains(1));
    EXPECT_FALSE(book.bestBid().has_value());
    EXPECT_EQ(events.cancelled[0], (std::pair<ob::OrderId, ob::Quantity>{1, 10}));
}

TEST_F(OrderBookTest, CancelUnknownOrderIsRejected) {
    EXPECT_FALSE(book.cancel(99));
    ASSERT_EQ(events.rejected.size(), 1u);
    EXPECT_EQ(events.rejected[0].second, RejectReason::UnknownOrder);
}

TEST_F(OrderBookTest, CancelTwiceRejectsSecondTime) {
    book.addLimit(1, Side::Buy, 100, 10);
    EXPECT_TRUE(book.cancel(1));
    EXPECT_FALSE(book.cancel(1));
}

TEST_F(OrderBookTest, CancelPartiallyFilledOrder) {
    book.addLimit(1, Side::Sell, 100, 10);
    book.addLimit(2, Side::Sell, 100, 10);
    book.addLimit(3, Side::Buy, 100, 4);  // order 1 now has 6 left
    EXPECT_TRUE(book.cancel(1));
    EXPECT_EQ(events.cancelled.back(), (std::pair<ob::OrderId, ob::Quantity>{1, 6}));
    EXPECT_EQ(book.volumeAt(Side::Sell, 100), 10u);
    EXPECT_EQ(book.depth(Side::Sell, 1), (std::vector<LevelInfo>{{100, 10, 1}}));
}

TEST_F(OrderBookTest, CancelMiddleOfQueuePreservesOrder) {
    book.addLimit(1, Side::Sell, 100, 1);
    book.addLimit(2, Side::Sell, 100, 1);
    book.addLimit(3, Side::Sell, 100, 1);
    book.cancel(2);
    book.addLimit(4, Side::Buy, 100, 2);
    expectTrade(0, 4, 1, 100, 1);
    expectTrade(1, 4, 3, 100, 1);
}

TEST_F(OrderBookTest, CancellingBestLevelMovesBestPrice) {
    book.addLimit(1, Side::Buy, 100, 1);
    book.addLimit(2, Side::Buy, 95, 1);
    book.addLimit(3, Side::Sell, 110, 1);
    book.addLimit(4, Side::Sell, 120, 1);
    book.cancel(1);
    book.cancel(3);
    EXPECT_EQ(book.bestBid(), 95);
    EXPECT_EQ(book.bestAsk(), 120);
}

// --- Modify -----------------------------------------------------------------

TEST_F(OrderBookTest, ModifyDownKeepsTimePriority) {
    book.addLimit(1, Side::Sell, 100, 10);
    book.addLimit(2, Side::Sell, 100, 10);
    EXPECT_TRUE(book.modify(1, 100, 3));
    EXPECT_EQ(book.volumeAt(Side::Sell, 100), 13u);
    book.addLimit(3, Side::Buy, 100, 3);
    expectTrade(0, 3, 1, 100, 3);  // order 1 is still first in line
}

TEST_F(OrderBookTest, ModifyUpLosesTimePriority) {
    book.addLimit(1, Side::Sell, 100, 10);
    book.addLimit(2, Side::Sell, 100, 10);
    EXPECT_TRUE(book.modify(1, 100, 20));
    book.addLimit(3, Side::Buy, 100, 5);
    expectTrade(0, 3, 2, 100, 5);  // order 2 is now ahead
}

TEST_F(OrderBookTest, ModifyPriceMovesOrder) {
    book.addLimit(1, Side::Buy, 100, 10);
    EXPECT_TRUE(book.modify(1, 90, 10));
    EXPECT_EQ(book.bestBid(), 90);
    EXPECT_EQ(book.volumeAt(Side::Buy, 100), 0u);
}

TEST_F(OrderBookTest, ModifyThatCrossesTrades) {
    book.addLimit(1, Side::Sell, 105, 4);
    book.addLimit(2, Side::Buy, 100, 10);
    EXPECT_TRUE(book.modify(2, 105, 10));
    expectTrade(0, 2, 1, 105, 4);
    EXPECT_EQ(book.bestBid(), 105);
    EXPECT_EQ(book.volumeAt(Side::Buy, 105), 6u);
}

TEST_F(OrderBookTest, ModifyToZeroCancels) {
    book.addLimit(1, Side::Buy, 100, 10);
    EXPECT_TRUE(book.modify(1, 100, 0));
    EXPECT_FALSE(book.contains(1));
}

TEST_F(OrderBookTest, ModifyRejectsUnknownAndOutOfRange) {
    EXPECT_FALSE(book.modify(7, 100, 1));
    book.addLimit(1, Side::Buy, 100, 10);
    EXPECT_FALSE(book.modify(1, 5'000, 10));
    EXPECT_EQ(book.volumeAt(Side::Buy, 100), 10u);  // unchanged
}

// --- IOC / FOK --------------------------------------------------------------

TEST_F(OrderBookTest, IocFillsWhatItCanAndCancelsRest) {
    book.addLimit(1, Side::Sell, 100, 4);
    EXPECT_TRUE(book.addLimit(2, Side::Buy, 100, 10, TimeInForce::IOC));
    expectTrade(0, 2, 1, 100, 4);
    EXPECT_FALSE(book.contains(2));
    EXPECT_EQ(events.cancelled.back(), (std::pair<ob::OrderId, ob::Quantity>{2, 6}));
}

TEST_F(OrderBookTest, IocWithNoLiquidityDoesNotRest) {
    book.addLimit(1, Side::Buy, 100, 10, TimeInForce::IOC);
    EXPECT_EQ(book.orderCount(), 0u);
    EXPECT_FALSE(book.bestBid().has_value());
}

TEST_F(OrderBookTest, FokNotFullyFillableDoesNothing) {
    book.addLimit(1, Side::Sell, 100, 5);
    book.addLimit(2, Side::Sell, 102, 5);
    book.addLimit(3, Side::Buy, 101, 8, TimeInForce::FOK);  // only 5 available at <= 101
    EXPECT_TRUE(events.trades.empty());
    EXPECT_EQ(events.cancelled.back(), (std::pair<ob::OrderId, ob::Quantity>{3, 8}));
    EXPECT_EQ(book.volumeAt(Side::Sell, 100), 5u);
}

TEST_F(OrderBookTest, FokFillableAcrossLevelsFills) {
    book.addLimit(1, Side::Sell, 100, 5);
    book.addLimit(2, Side::Sell, 102, 5);
    book.addLimit(3, Side::Buy, 102, 8, TimeInForce::FOK);
    ASSERT_EQ(events.trades.size(), 2u);
    expectTrade(1, 3, 2, 102, 3);
    EXPECT_TRUE(events.cancelled.empty());
}

// --- Rejections ---------------------------------------------------------------

TEST_F(OrderBookTest, RejectsBadOrders) {
    EXPECT_FALSE(book.addLimit(0, Side::Buy, 100, 1));
    EXPECT_FALSE(book.addLimit(1, Side::Buy, 100, 0));
    EXPECT_FALSE(book.addLimit(2, Side::Buy, 0, 1));
    EXPECT_FALSE(book.addLimit(3, Side::Buy, 1'001, 1));
    EXPECT_TRUE(book.addLimit(4, Side::Buy, 100, 1));
    EXPECT_FALSE(book.addLimit(4, Side::Sell, 200, 1));
    EXPECT_FALSE(book.addMarket(4, Side::Sell, 1));

    std::vector<RejectReason> reasons;
    for (const auto& r : events.rejected) reasons.push_back(r.second);
    EXPECT_EQ(reasons, (std::vector<RejectReason>{
                           RejectReason::InvalidOrderId, RejectReason::InvalidQuantity,
                           RejectReason::PriceOutOfRange, RejectReason::PriceOutOfRange,
                           RejectReason::DuplicateOrderId, RejectReason::DuplicateOrderId}));
    EXPECT_EQ(book.orderCount(), 1u);
}

TEST(OrderBookPool, RejectsWhenPoolIsFullAndRecoversAfterCancel) {
    RecordingListener events;
    OrderBook book({.minPrice = 1, .maxPrice = 100, .maxOrders = 2}, events);
    EXPECT_TRUE(book.addLimit(1, Side::Buy, 10, 1));
    EXPECT_TRUE(book.addLimit(2, Side::Buy, 11, 1));
    EXPECT_FALSE(book.addLimit(3, Side::Buy, 12, 1));
    EXPECT_EQ(events.rejected.back().second, RejectReason::PoolExhausted);
    // IOC never rests, so it is still allowed to trade.
    EXPECT_TRUE(book.addLimit(4, Side::Sell, 11, 1, TimeInForce::IOC));
    EXPECT_TRUE(book.addLimit(3, Side::Buy, 12, 1));
    EXPECT_EQ(book.validate(), "");
}

TEST(OrderBookConfig, RejectsInvalidConfig) {
    ob::NullListener listener;
    EXPECT_THROW(OrderBook({.minPrice = 0, .maxPrice = 10, .maxOrders = 1}, listener),
                 std::invalid_argument);
    EXPECT_THROW(OrderBook({.minPrice = 10, .maxPrice = 5, .maxOrders = 1}, listener),
                 std::invalid_argument);
}

}  // namespace
