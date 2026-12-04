// Replay a CSV file of order messages through the book and print what happens.
//
// Usage: replay <file.csv> [--quiet] [--depth N]
//
// One message per line ('#' starts a comment, blank lines are skipped):
//   A,<id>,<B|S>,<price>,<qty>[,GTC|IOC|FOK]   add limit order (default GTC)
//   M,<id>,<B|S>,<qty>                          add market order
//   C,<id>                                      cancel
//   R,<id>,<new_price>,<new_qty>                modify (replace)

#include <charconv>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "ob/order_book.hpp"

namespace {

using namespace ob;

class PrintingListener : public EventListener {
public:
    explicit PrintingListener(bool quiet) : quiet_(quiet) {}

    void onAccepted(OrderId id) override {
        if (!quiet_) std::printf("  ACCEPT   id=%llu\n", ull(id));
    }
    void onRejected(OrderId id, RejectReason reason) override {
        ++rejects;
        if (!quiet_) std::printf("  REJECT   id=%llu reason=%s\n", ull(id), toString(reason));
    }
    void onTrade(const Trade& t) override {
        ++trades;
        volume += t.quantity;
        if (!quiet_) {
            std::printf("  TRADE    %s aggressor=%llu resting=%llu qty=%u @ %lld\n",
                        toString(t.aggressorSide), ull(t.aggressorId), ull(t.restingId), t.quantity,
                        static_cast<long long>(t.price));
        }
    }
    void onCancelled(OrderId id, Quantity remaining) override {
        if (!quiet_) std::printf("  CANCEL   id=%llu remaining=%u\n", ull(id), remaining);
    }
    void onModified(OrderId id, Price price, Quantity qty) override {
        if (!quiet_) std::printf("  MODIFY   id=%llu -> qty=%u @ %lld\n", ull(id), qty, static_cast<long long>(price));
    }

    std::uint64_t trades = 0;
    std::uint64_t volume = 0;
    std::uint64_t rejects = 0;

private:
    static unsigned long long ull(OrderId id) { return static_cast<unsigned long long>(id); }
    bool quiet_;
};

std::vector<std::string_view> split(std::string_view line) {
    std::vector<std::string_view> fields;
    while (true) {
        const auto comma = line.find(',');
        fields.push_back(line.substr(0, comma));
        if (comma == std::string_view::npos) break;
        line.remove_prefix(comma + 1);
    }
    return fields;
}

template <typename T>
bool parseNumber(std::string_view text, T& out) {
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
    return ec == std::errc{} && ptr == text.data() + text.size();
}

bool parseSide(std::string_view text, Side& out) {
    if (text == "B") { out = Side::Buy; return true; }
    if (text == "S") { out = Side::Sell; return true; }
    return false;
}

bool parseTif(std::string_view text, TimeInForce& out) {
    if (text == "GTC") { out = TimeInForce::GTC; return true; }
    if (text == "IOC") { out = TimeInForce::IOC; return true; }
    if (text == "FOK") { out = TimeInForce::FOK; return true; }
    return false;
}

// Returns false if the line is malformed.
bool execute(OrderBook& book, const std::vector<std::string_view>& f) {
    OrderId id{};
    Side side{};
    Price price{};
    Quantity qty{};
    if (f.size() < 2 || !parseNumber(f[1], id)) return false;

    if (f[0] == "A" && (f.size() == 5 || f.size() == 6)) {
        TimeInForce tif = TimeInForce::GTC;
        if (!parseSide(f[2], side) || !parseNumber(f[3], price) || !parseNumber(f[4], qty)) return false;
        if (f.size() == 6 && !parseTif(f[5], tif)) return false;
        book.addLimit(id, side, price, qty, tif);
        return true;
    }
    if (f[0] == "M" && f.size() == 4) {
        if (!parseSide(f[2], side) || !parseNumber(f[3], qty)) return false;
        book.addMarket(id, side, qty);
        return true;
    }
    if (f[0] == "C" && f.size() == 2) {
        book.cancel(id);
        return true;
    }
    if (f[0] == "R" && f.size() == 4) {
        if (!parseNumber(f[2], price) || !parseNumber(f[3], qty)) return false;
        book.modify(id, price, qty);
        return true;
    }
    return false;
}

void printBook(const OrderBook& book, std::size_t levels) {
    const auto asks = book.depth(Side::Sell, levels);
    const auto bids = book.depth(Side::Buy, levels);
    std::printf("\n        price        qty  orders\n");
    for (auto it = asks.rbegin(); it != asks.rend(); ++it) {
        std::printf("  ASK %9lld %10llu %7u\n", static_cast<long long>(it->price),
                    static_cast<unsigned long long>(it->quantity), it->orderCount);
    }
    std::printf("  ---------------------------------\n");
    for (const auto& level : bids) {
        std::printf("  BID %9lld %10llu %7u\n", static_cast<long long>(level.price),
                    static_cast<unsigned long long>(level.quantity), level.orderCount);
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <file.csv> [--quiet] [--depth N]\n", argv[0]);
        return 2;
    }
    bool quiet = false;
    std::size_t depthLevels = 5;
    for (int i = 2; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--quiet") {
            quiet = true;
        } else if (arg == "--depth" && i + 1 < argc) {
            depthLevels = std::stoul(argv[++i]);
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    std::ifstream in(argv[1]);
    if (!in) {
        std::fprintf(stderr, "cannot open %s\n", argv[1]);
        return 1;
    }

    // Read everything first so file I/O is not part of the timed replay.
    std::vector<std::string> lines;
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line.front() == '#') continue;
        lines.push_back(std::move(line));
    }

    PrintingListener listener(quiet);
    OrderBook book(BookConfig{.minPrice = 1, .maxPrice = 1'000'000, .maxOrders = 1 << 20}, listener);

    std::size_t malformed = 0;
    const auto start = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (!quiet) std::printf("> %s\n", lines[i].c_str());
        if (!execute(book, split(lines[i]))) {
            ++malformed;
            std::fprintf(stderr, "line %zu: malformed: %s\n", i + 1, lines[i].c_str());
        }
    }
    const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);

    printBook(book, depthLevels);
    std::printf("\nmessages: %zu  malformed: %zu  trades: %llu  volume: %llu  rejects: %llu\n",
                lines.size(), malformed, static_cast<unsigned long long>(listener.trades),
                static_cast<unsigned long long>(listener.volume),
                static_cast<unsigned long long>(listener.rejects));
    std::printf("resting orders: %zu  replay time: %.3f ms\n", book.orderCount(), elapsed.count());
    return malformed == 0 ? 0 : 1;
}
