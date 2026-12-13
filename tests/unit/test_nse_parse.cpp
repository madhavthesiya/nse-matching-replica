// Parser and writer tests for NSE layout v1.11. All records here are synthetic:
// real NSE data never enters the repository or CI.

#include "nse/day.hpp"
#include "nse/parse.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cstdint>
#include <string>

using namespace nse;
using namespace nse::data;
using Catch::Matchers::ContainsSubstring;

namespace {

// Midnight of 10 Apr 2024 in jiffies: 16,171 days after 1 Jan 1980
// (44 years incl. 11 leap days = 16,071 days to 1 Jan 2024, plus 31 + 29 + 31 + 9).
constexpr Jiffies kMidnight = Jiffies{16'171} * 86'400 * 65'536;
constexpr Jiffies at(int h, int m, int s, Jiffies frac = 0) {
    return kMidnight + (Jiffies{h} * 3600 + m * 60 + s) * 65'536 + frac;
}

OrderLine sample_order() {
    OrderLine o;
    o.session = Session::Regular;
    o.order_id = 1'000'000'000'012'345;
    o.time = at(9, 15, 0, 1234);
    o.side = Side::Sell;
    o.activity = Activity::Modify;
    o.symbol = "M&M";
    o.series = "EQ";
    o.disclosed = 40;
    o.qty = 150;
    o.price = 123'455;
    o.trigger = 0;
    o.market = false;
    o.stop_loss = false;
    o.ioc = true;
    o.algo = 1;
    o.client = 3;
    return o;
}

TradeLine sample_trade() {
    TradeLine t;
    t.session = Session::PreOpen;
    t.trade_id = 2'024'041'000'000'777;
    t.time = at(9, 7, 42, 100);
    t.symbol = "RELIANCE";
    t.series = "EQ";
    t.price = 293'000;
    t.qty = 25;
    t.buy_id = 1'000'000'000'000'101;
    t.buy_algo = 0;
    t.buy_client = 3;
    t.sell_id = 1'000'000'000'000'202;
    t.sell_algo = 1;
    t.sell_client = 2;
    return t;
}

Contract sample_option() {
    return Contract{"HDFCBANK", "OPTSTK", "25Apr2024", 155'000, "CE"};
}

FoOrderLine sample_fo_order() {
    FoOrderLine o;
    o.session = Session::Regular;
    o.order_id = 2'400'000'000'012'345;
    o.time = at(9, 15, 3, 777);
    o.side = Side::Buy;
    o.activity = Activity::Entry;
    o.contract = sample_option();
    o.disclosed = 1'100;
    o.qty = 1'100;
    o.price = 2'345;
    o.trigger = 0;
    o.ioc = true;
    o.combination = Combination::TwoLeg;
    o.algo = 0;
    o.client = 2;
    o.price_negative = false;
    return o;
}

FoTradeLine sample_fo_trade() {
    FoTradeLine t;
    t.session = Session::Regular;
    t.trade_id = 20'240'410'906'000'116;
    t.time = at(9, 15, 0, 1500);
    t.contract = Contract{"SBIN", "FUTSTK", "30May2024", 0, "FF"};
    t.price = 76'510;
    t.qty = 1'500;
    t.buy_id = 2'400'000'000'000'707;
    t.buy_algo = 0;
    t.buy_client = 2;
    t.sell_id = 2'400'000'000'000'708;
    t.sell_algo = 1;
    t.sell_client = 3;
    return t;
}

} // namespace

TEST_CASE("an order line round-trips through the writer and parser", "[nse][parse]") {
    const OrderLine o = sample_order();
    const std::string line = format_order_line(o);
    REQUIRE(line.size() == kOrderLineLength);
    // Spot-check the fixed offsets from docs/data-format.md.
    CHECK(line.substr(0, 6) == "RMCASH");
    CHECK(line.substr(6, 16) == "1000000000012345");
    CHECK(line[36] == 'S');
    CHECK(line[37] == '4');
    CHECK(line.substr(38, 10) == "bbbbbbbM&M");
    CHECK(line.substr(48, 2) == "EQ");
    CHECK(line.substr(66, 8) == "00123455");
    CHECK(line.substr(82, 5) == "NNY13");

    const auto parsed = parse_order_line(line);
    REQUIRE(parsed.has_value());
    CHECK(*parsed == o);
}

TEST_CASE("a trade line round-trips through the writer and parser", "[nse][parse]") {
    const TradeLine t = sample_trade();
    const std::string line = format_trade_line(t);
    REQUIRE(line.size() == kTradeLineLength);
    CHECK(line.substr(0, 6) == "POCASH");
    CHECK(line.substr(36, 10) == "bbRELIANCE");
    CHECK(line.substr(64, 16) == "1000000000000101");
    CHECK(line.substr(82, 16) == "1000000000000202");

    const auto parsed = parse_trade_line(line);
    REQUIRE(parsed.has_value());
    CHECK(*parsed == t);
}

TEST_CASE("a trailing carriage return is tolerated", "[nse][parse]") {
    const std::string line = format_order_line(sample_order()) + "\r";
    CHECK(parse_order_line(line).has_value());
}

TEST_CASE("bad order lines are rejected with the field named", "[nse][parse]") {
    const std::string good = format_order_line(sample_order());
    std::string error;

    const auto expect_error = [&](std::string line, const char* field) {
        error.clear();
        CHECK_FALSE(parse_order_line(line, &error).has_value());
        CHECK_THAT(error, ContainsSubstring(field));
    };

    expect_error(good.substr(0, 86), "wrong length");
    expect_error(good + "0", "wrong length");
    expect_error("XX" + good.substr(2), "record indicator");
    expect_error(good.substr(0, 2) + "CAS1" + good.substr(6), "segment");

    std::string bad = good;
    bad[10] = 'x';
    expect_error(bad, "order number");
    bad = good;
    bad[36] = 'X';
    expect_error(bad, "side");
    bad = good;
    bad[37] = '2';
    expect_error(bad, "activity");
    bad = good;
    bad.replace(38, 10, "bbbbbbbbbb");
    expect_error(bad, "symbol");
    bad = good;
    bad[49] = 'q';
    expect_error(bad, "series");
    bad = good;
    bad[60] = ' ';
    expect_error(bad, "quantity");
    bad = good;
    bad[70] = '-';
    expect_error(bad, "price");
    bad = good;
    bad[84] = 'y';
    expect_error(bad, "IOC flag");
    bad = good;
    bad[86] = 'C';
    expect_error(bad, "client type");
}

TEST_CASE("bad trade lines are rejected with the field named", "[nse][parse]") {
    const std::string good = format_trade_line(sample_trade());
    std::string error;
    std::string bad = good;
    bad[70] = 'Z';
    CHECK_FALSE(parse_trade_line(bad, &error).has_value());
    CHECK_THAT(error, ContainsSubstring("buy order number"));
    CHECK_FALSE(parse_trade_line(good.substr(1), &error).has_value());
    CHECK_THAT(error, ContainsSubstring("wrong length"));
}

TEST_CASE("corrupting any single byte never crashes the parser", "[nse][parse][fuzz]") {
    // Cheap exhaustive fuzz: every position, a handful of replacement bytes.
    // Run under ASan/UBSan in CI, so an out-of-bounds read would fail the build.
    const std::string order = format_order_line(sample_order());
    const std::string trade = format_trade_line(sample_trade());
    const char replacements[] = {'\0', ' ', 'b', 'Z', '9', '\xff', '\n', '-'};
    std::size_t rejected = 0;
    for (std::size_t i = 0; i < order.size(); ++i) {
        for (const char c : replacements) {
            std::string line = order;
            line[i] = c;
            rejected += !parse_order_line(line).has_value();
        }
    }
    for (std::size_t i = 0; i < trade.size(); ++i) {
        for (const char c : replacements) {
            std::string line = trade;
            line[i] = c;
            rejected += !parse_trade_line(line).has_value();
        }
    }
    CHECK(rejected > 0);
}

TEST_CASE("the writer refuses values that don't fit their field", "[nse][parse]") {
    OrderLine o = sample_order();
    o.qty = 123'456'789; // 9 digits into an 8-digit field
    CHECK_THROWS(format_order_line(o));
    o = sample_order();
    o.symbol = "ELEVENCHARS";
    CHECK_THROWS(format_order_line(o));
    o = sample_order();
    o.price = -5;
    CHECK_THROWS(format_order_line(o));
}

TEST_CASE("an F&O order line round-trips, at the documented offsets", "[nse][parse][fo]") {
    const FoOrderLine o = sample_fo_order();
    const std::string line = format_fo_order_line(o);
    REQUIRE(line.size() == kFoOrderLineLength);
    // Offsets from docs/data-format.md.
    CHECK(line.substr(0, 6) == "RMFAOb");
    CHECK(line.substr(6, 16) == "2400000000012345");
    CHECK(line.substr(36, 2) == "B1");
    CHECK(line.substr(38, 10) == "bbHDFCBANK");
    CHECK(line.substr(48, 6) == "OPTSTK");
    CHECK(line.substr(54, 9) == "25Apr2024");
    CHECK(line.substr(63, 8) == "00155000");
    CHECK(line.substr(71, 2) == "CE");
    CHECK(line.substr(73, 8) == "00001100");
    CHECK(line.substr(81, 8) == "00001100");
    CHECK(line.substr(89, 8) == "00002345");
    CHECK(line.substr(105, 7) == "NNY202Y");

    const auto parsed = parse_fo_order_line(line);
    REQUIRE(parsed.has_value());
    CHECK(*parsed == o);

    // A spread order with a negative price: the sign is the last byte.
    FoOrderLine spread = o;
    spread.combination = Combination::Spread;
    spread.price_negative = true;
    const std::string spread_line = format_fo_order_line(spread);
    CHECK(spread_line.substr(108, 1) == "S");
    CHECK(spread_line.back() == 'N');
    CHECK(parse_fo_order_line(spread_line) == spread);
}

TEST_CASE("an F&O trade line round-trips, with a 17-digit trade number", "[nse][parse][fo]") {
    const FoTradeLine t = sample_fo_trade();
    const std::string line = format_fo_trade_line(t);
    REQUIRE(line.size() == kFoTradeLineLength);
    CHECK(line.substr(0, 6) == "RMFAOb");
    CHECK(line.substr(6, 17) == "20240410906000116");
    CHECK(line.substr(37, 10) == "bbbbbbSBIN");
    CHECK(line.substr(47, 6) == "FUTSTK");
    CHECK(line.substr(53, 9) == "30May2024");
    CHECK(line.substr(62, 8) == "00000000");
    CHECK(line.substr(70, 2) == "FF");
    CHECK(line.substr(72, 8) == "00076510");
    CHECK(line.substr(80, 8) == "00001500");
    CHECK(line.substr(88, 16) == "2400000000000707");
    CHECK(line.substr(104, 2) == "02");
    CHECK(line.substr(106, 16) == "2400000000000708");
    CHECK(line.substr(122, 2) == "13");

    const auto parsed = parse_fo_trade_line(line);
    REQUIRE(parsed.has_value());
    CHECK(*parsed == t);
}

TEST_CASE("bad F&O lines are rejected with the field named", "[nse][parse][fo]") {
    const std::string good = format_fo_order_line(sample_fo_order());
    std::string error;
    const auto expect_error = [&](std::string line, const char* field) {
        error.clear();
        CHECK_FALSE(parse_fo_order_line(line, &error).has_value());
        CHECK_THAT(error, ContainsSubstring(field));
    };

    expect_error(good.substr(0, 111), "wrong length");
    expect_error(good.substr(0, 2) + "CASH" + good.substr(6), "segment");
    std::string bad = good;
    bad.replace(48, 6, "OPTCUR");
    expect_error(bad, "instrument");
    bad = good;
    bad.replace(54, 9, "25Xyz2024");
    expect_error(bad, "expiry");
    bad = good;
    bad.replace(54, 9, "2XApr2024");
    expect_error(bad, "expiry");
    bad = good;
    bad[66] = 'x';
    expect_error(bad, "strike");
    bad = good;
    bad.replace(71, 2, "CX");
    expect_error(bad, "option type");
    bad = good;
    bad[108] = '4';
    expect_error(bad, "combination");
    bad = good;
    bad[111] = '-';
    expect_error(bad, "price sign");
    // A CM line is not an F&O line.
    expect_error(format_order_line(sample_order()), "wrong length");

    // Expiry months are accepted in any letter case, and kept as written.
    bad = good;
    bad.replace(54, 9, "28JUN2012");
    const auto upper = parse_fo_order_line(bad);
    REQUIRE(upper.has_value());
    CHECK(upper->contract.expiry == "28JUN2012");

    const std::string trade = format_fo_trade_line(sample_fo_trade());
    CHECK_FALSE(parse_fo_trade_line(trade.substr(0, 123), &error).has_value());
    CHECK_THAT(error, ContainsSubstring("wrong length"));
    bad = trade;
    bad[10] = 'x';
    CHECK_FALSE(parse_fo_trade_line(bad, &error).has_value());
    CHECK_THAT(error, ContainsSubstring("trade number"));
}

TEST_CASE("corrupting any single byte of an F&O line never crashes the parser",
          "[nse][parse][fo][fuzz]") {
    const std::string order = format_fo_order_line(sample_fo_order());
    const std::string trade = format_fo_trade_line(sample_fo_trade());
    const char replacements[] = {'\0', ' ', 'b', 'Z', '9', '\xff', '\n', '-'};
    std::size_t rejected = 0;
    for (std::size_t i = 0; i < order.size(); ++i) {
        for (const char c : replacements) {
            std::string line = order;
            line[i] = c;
            rejected += !parse_fo_order_line(line).has_value();
        }
    }
    for (std::size_t i = 0; i < trade.size(); ++i) {
        for (const char c : replacements) {
            std::string line = trade;
            line[i] = c;
            rejected += !parse_fo_trade_line(line).has_value();
        }
    }
    CHECK(rejected > 0);
}

TEST_CASE("the F&O writer refuses values that don't fit their field", "[nse][parse][fo]") {
    FoOrderLine o = sample_fo_order();
    o.contract.instrument = "OPT";
    CHECK_THROWS(format_fo_order_line(o));
    o = sample_fo_order();
    o.contract.expiry = "25Apr24";
    CHECK_THROWS(format_fo_order_line(o));
    o = sample_fo_order();
    o.contract.strike = 123'456'789;
    CHECK_THROWS(format_fo_order_line(o));
    FoTradeLine t = sample_fo_trade();
    t.trade_id = 100'000'000'000'000'000; // 18 digits into a 17-digit field
    CHECK_THROWS(format_fo_trade_line(t));
}

TEST_CASE("test symbols are recognised", "[nse][parse]") {
    CHECK(is_test_symbol("11NSETEST"));
    CHECK(is_test_symbol("NSETEST"));
    CHECK_FALSE(is_test_symbol("RELIANCE"));
}

TEST_CASE("jiffies convert to IST time of day", "[nse][time]") {
    CHECK(format_time_of_day(at(9, 15, 0)) == "09:15:00.000");
    CHECK(format_time_of_day(at(9, 15, 12, 1704)) == "09:15:12.026"); // 1704/65536 s = 26.0 ms
    CHECK(format_time_of_day(at(23, 59, 59, 65'535)) == "23:59:59.999");
    CHECK(time_of_day(at(9, 0, 0)) == Jiffies{9} * 3600 * 65'536);
    CHECK(same_day_at(at(14, 3, 2, 77), 9, 15, 0) == at(9, 15, 0));
}

TEST_CASE("rupee prices convert exactly to paise", "[nse][bhav]") {
    CHECK(parse_rupees("97.44") == 9744);
    CHECK(parse_rupees("112") == 11'200);
    CHECK(parse_rupees("0.5") == 50);
    CHECK(parse_rupees("2930.05") == 293'005);
    CHECK_FALSE(parse_rupees("").has_value());
    CHECK_FALSE(parse_rupees("1.234").has_value()); // more than two decimals
    CHECK_FALSE(parse_rupees("1.").has_value());
    CHECK_FALSE(parse_rupees("-1").has_value());
    CHECK_FALSE(parse_rupees("12a").has_value());
}

TEST_CASE("a bhavcopy line parses into paise", "[nse][bhav]") {
    const auto row = parse_bhav_line(
        "RELIANCE,EQ,2930,2950.5,2915.05,2940.1,2941,2925.35,5000000,14700000000,10-APR-2024,"
        "123456,INE002A01018,");
    REQUIRE(row.has_value());
    CHECK(row->symbol == "RELIANCE");
    CHECK(row->series == "EQ");
    CHECK(row->open == 293'000);
    CHECK(row->high == 295'050);
    CHECK(row->low == 291'505);
    CHECK(row->close == 294'010);
    CHECK(row->prev_close == 292'535);
    CHECK(row->volume == 5'000'000);
    CHECK(row->trades == 123'456);
    CHECK_FALSE(parse_bhav_line("RELIANCE,EQ,abc,1,1,1,1,1,1,1,x,1,ISIN,").has_value());
    CHECK_FALSE(parse_bhav_line("TOO,FEW,FIELDS").has_value());
}
