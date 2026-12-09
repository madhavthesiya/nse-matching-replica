// Day loader tests on small synthetic NSE-format files written to a temp directory.

#include "nse/day.hpp"
#include "nse/parse.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace nse;
using namespace nse::data;
using Catch::Matchers::ContainsSubstring;
namespace fs = std::filesystem;

namespace {

struct TempDir {
    fs::path path;
    TempDir() {
        path = fs::temp_directory_path() /
               ("nse_day_test_" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    fs::path write(const std::string& name, const std::vector<std::string>& lines) const {
        const fs::path file = path / name;
        std::ofstream out(file, std::ios::binary);
        for (const std::string& line : lines) {
            out << line << '\n';
        }
        return file;
    }
};

OrderLine order(OrderId id, const std::string& symbol, Activity activity, Qty qty, Price price) {
    OrderLine o;
    o.session = Session::Regular;
    o.order_id = id;
    o.time = 91'566'000'000'000 + static_cast<Jiffies>(id);
    o.side = Side::Buy;
    o.activity = activity;
    o.symbol = symbol;
    o.series = "EQ";
    o.qty = qty;
    o.price = price;
    o.algo = 1;
    o.client = 3;
    return o;
}

TradeLine trade(std::uint64_t id, const std::string& symbol, OrderId buy, OrderId sell) {
    TradeLine t;
    t.session = Session::Regular;
    t.trade_id = id;
    t.time = 91'566'000'000'100;
    t.symbol = symbol;
    t.series = "EQ";
    t.price = 10'000;
    t.qty = 5;
    t.buy_id = buy;
    t.sell_id = sell;
    return t;
}

} // namespace

TEST_CASE("load_day filters test symbols and assigns dense instrument ids", "[nse][day]") {
    TempDir dir;
    const auto orders = dir.write(
        "orders.txt", {
                          format_order_line(order(1, "11NSETEST", Activity::Entry, 5, 100)),
                          format_order_line(order(2, "ABC", Activity::Entry, 10, 10'000)),
                          format_order_line(order(3, "XYZ", Activity::Entry, 7, 20'000)),
                          format_order_line(order(2, "ABC", Activity::Modify, 6, 10'000)),
                          format_order_line(order(3, "XYZ", Activity::Cancel, 7, 20'000)),
                      });
    const auto trades = dir.write("trades.txt", {
                                                    format_trade_line(trade(9, "11NSETEST", 1, 1)),
                                                    format_trade_line(trade(10, "ABC", 2, 4)),
                                                });

    const Day day = load_day(orders, trades);
    CHECK(day.counts.order_lines == 5);
    CHECK(day.counts.order_lines_test == 1);
    CHECK(day.counts.trade_lines == 2);
    CHECK(day.counts.trade_lines_test == 1);
    REQUIRE(day.orders.size() == 4);
    REQUIRE(day.trades.size() == 1);

    REQUIRE(day.instruments.size() == 2);
    CHECK(day.instruments.name(0) == "ABC-EQ");
    CHECK(day.instruments.name(1) == "XYZ-EQ");
    CHECK(day.instruments.find("ABC", "EQ") == SymbolId{0});
    CHECK_FALSE(day.instruments.find("ABC", "BE").has_value());

    CHECK(day.orders[0].symbol == 0);
    CHECK(day.orders[1].symbol == 1);
    CHECK(day.orders[2].activity == Activity::Modify);
    CHECK(day.orders[2].qty == 6);
    CHECK(day.trades[0].buy_id == 2);
    CHECK(day.trades[0].symbol == 0);
}

TEST_CASE("load_day stops at the first bad line and says where", "[nse][day]") {
    TempDir dir;
    std::string bad = format_order_line(order(2, "ABC", Activity::Entry, 10, 10'000));
    bad[36] = 'Q';
    const auto orders = dir.write(
        "orders.txt", {format_order_line(order(1, "ABC", Activity::Entry, 1, 5)), bad});
    const auto trades = dir.write("trades.txt", {});
    CHECK_THROWS_WITH(load_day(orders, trades), ContainsSubstring("orders.txt:2: side"));
}

TEST_CASE("load_day reports a missing file", "[nse][day]") {
    TempDir dir;
    CHECK_THROWS_WITH(load_day(dir.path / "nope.txt", dir.path / "nope2.txt"),
                      ContainsSubstring("cannot open"));
}

TEST_CASE("load_bhavcopy checks the header and parses rows", "[nse][bhav]") {
    TempDir dir;
    const std::string header =
        "SYMBOL,SERIES,OPEN,HIGH,LOW,CLOSE,LAST,PREVCLOSE,TOTTRDQTY,TOTTRDVAL,TIMESTAMP,"
        "TOTALTRADES,ISIN,";
    const auto good = dir.write("bhav.csv", {header,
                                             "ABC,EQ,100,101,99,100.5,100.5,99.95,10,1000,"
                                             "10-APR-2024,3,INE000000000,"});
    const auto rows = load_bhavcopy(good);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].open == 10'000);
    CHECK(rows[0].prev_close == 9'995);

    const auto wrong_header = dir.write("bad.csv", {"SYMBOL,OPEN", "ABC,1"});
    CHECK_THROWS_WITH(load_bhavcopy(wrong_header), ContainsSubstring("header"));
}
