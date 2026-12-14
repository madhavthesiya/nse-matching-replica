// The replication report and golden files (plan section 10.5) on small hand-built days.

#include "day_builder.hpp"
#include "fo_sample.hpp"
#include "replay/fnv.hpp"
#include "replay/engine_log.hpp"
#include "replay/report.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <sstream>
#include <string>

using namespace nse;
using namespace nse::data;
using namespace nse::testing;
using namespace nse::replay;

namespace {

struct Reports {
    OracleReport o;
    AuctionReport a;
    MatchingReport m;
    MatchingRules rules;
};

Reports run_all(DayBuilder& d) {
    d.rm(1'000, 999'999, Activity::Entry, Side::Buy, 1, 5'000); // dropped: final jiffy
    return Reports{run_oracle(d.day, d.bhav), run_auction(d.day, d.bhav), run_matching(d.day, d.bhav), {}};
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

std::string read(const std::filesystem::path& p) {
    std::ifstream in(p);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

} // namespace

TEST_CASE("report: only the self-trade classes count as an inferred rule") {
    CHECK(category_of(MismatchClass::SelfTrade) == ReportCategory::InferredRule);
    CHECK(category_of(MismatchClass::SelfTradeIncoming) == ReportCategory::InferredRule);
    for (const MismatchClass c : {MismatchClass::StopLoss, MismatchClass::DisclosedQty, MismatchClass::MarketOrder,
                                  MismatchClass::MarketRemainder, MismatchClass::Modify, MismatchClass::Ioc,
                                  MismatchClass::Other}) {
        CHECK(category_of(c) == ReportCategory::Unexplained);
    }
}

TEST_CASE("report: a day that matches passes S5 and S6 with no differences") {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(10, 2, Activity::Entry, Side::Buy, 4, 10'000);
    d.rm_trade(11, 2, 1, 4, 10'000);
    const Reports r = run_all(d);
    const std::string json = replication_json({d.day, r.o, r.a, r.m, r.rules}, "{\"cpu\": \"test\"}");
    INFO(json);
    CHECK(r.m.nse_trades_by_kind[static_cast<std::size_t>(TradeKind::Plain)] == 1);
    CHECK(contains(json, "\"S5\""));
    CHECK(contains(json, "\"every_gap_explained\": true"));
    CHECK(contains(json, "\"engine_bug\": 0"));
    CHECK(contains(json, "\"differences\": [\n  ]"));
    CHECK(contains(json, "\"machine\": {\"cpu\": \"test\"}"));
}

TEST_CASE("report: the cancel-active IOC is an inferred rule, and its trades are counted by kind") {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000).disclosed = 5; // an iceberg
    d.rm(1, 2, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(10, 3, Activity::Entry, Side::Buy, 20, 10'000).ioc = true;
    d.rm_trade(11, 3, 1, 5, 10'000);
    d.rm(12, 3, Activity::Cancel, Side::Buy, 15, 10'000); // order 2 stays: cancel active
    const Reports r = run_all(d);
    const std::string json = replication_json({d.day, r.o, r.a, r.m, r.rules}, "");
    INFO(json);
    CHECK(r.m.nse_trades_by_kind[static_cast<std::size_t>(TradeKind::Iceberg)] == 1);
    CHECK(r.m.trades_matched_by_kind[static_cast<std::size_t>(TradeKind::Iceberg)] == 0);
    REQUIRE(r.m.differences.size() == 1);
    CHECK(r.m.differences.front().cls == MismatchClass::SelfTradeIncoming);
    CHECK(contains(json, "\"category\": \"inferred_rule_not_reproduced\""));
    CHECK(contains(json, "\"unexplained\": 0"));
    CHECK_FALSE(contains(json, "\"machine\""));
}

TEST_CASE("report: the golden files hold one row per instrument, with FNV-1a hashes") {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(10, 2, Activity::Entry, Side::Buy, 4, 10'000);
    d.rm_trade(11, 2, 1, 4, 10'000);
    const Reports r = run_all(d);
    const auto dir = std::filesystem::temp_directory_path() / "nse-golden-test";
    std::filesystem::remove_all(dir);
    write_golden({d.day, r.o, r.a, r.m, r.rules}, dir);

    std::uint64_t h = kFnvOffset;
    for (const std::uint64_t v : {2ULL, 1ULL, 10'000ULL, 4ULL}) {
        h = fnv_mix(h, v);
    }
    char hex[20];
    std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(h));
    CHECK(read(dir / "mode-m.csv") ==
          "instrument,nse_trades,matched,matched_before_divergence,differences,our_trades,our_trades_hash\n"
          "AAA-EQ,1,1,1,0,1," + std::string(hex) + "\n");
    CHECK(read(dir / "auction.csv") == "instrument,price,volume,fills,fills_hash\n"); // no pre-open
    CHECK(read(dir / "book-0915.csv") == "instrument,resting_orders,book_hash\n");    // empty at 09:15
    std::filesystem::remove_all(dir);
}

TEST_CASE("report: F&O gets its own object and golden files, the CM keys unchanged") {
    // CM: one trade. F&O: a future, one trade, and order 1's rest still in the book at the end.
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(10, 2, Activity::Entry, Side::Buy, 4, 10'000);
    d.rm_trade(11, 2, 1, 4, 10'000);
    const Reports r = run_all(d);
    FoDay f;
    const SymbolId fut = f.contract(kFut);
    f.rm(0, 1, fut, Activity::Entry, Side::Sell, 1'100, 146'000);
    f.rm(10, 2, fut, Activity::Entry, Side::Buy, 550, 146'000);
    f.trade(10, fut, 2, 1, 550, 146'000);
    f.end();
    const OracleReport fo_o = run_oracle(f.day, {});
    const MatchingReport fo_m = run_matching(f.day, {});
    const MatchingRules rules;
    const FoReplicationRun fo{f.day, fo_o, fo_m, rules};

    const std::string cm_only = replication_json({d.day, r.o, r.a, r.m, r.rules}, "");
    const std::string both = replication_json({d.day, r.o, r.a, r.m, r.rules}, "", &fo);
    INFO(both);
    CHECK_FALSE(contains(cm_only, "\"fo\""));
    // The CM part is the same text; "fo" closes the object.
    CHECK(both.substr(0, cm_only.size() - 3) == cm_only.substr(0, cm_only.size() - 3));
    CHECK(contains(both, "\"fo\": {"));
    CHECK(contains(both, "\"status\": \"none: no pre-open in F&O\""));
    CHECK(contains(both, "\"multi_leg_rule\": {"));
    CHECK(contains(both, "\"rule_failures\": 0"));
    CHECK(contains(both, "\"trades_matched_before_divergence\": 1"));

    const auto dir = std::filesystem::temp_directory_path() / "nse-fo-golden-test";
    std::filesystem::remove_all(dir);
    write_fo_golden(fo, dir);
    const auto hash = [](std::initializer_list<std::uint64_t> values) {
        std::uint64_t h = kFnvOffset;
        for (const std::uint64_t v : values) {
            h = fnv_mix(h, v);
        }
        char hex[20];
        std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(h));
        return std::string(hex);
    };
    const std::string name = "HDFCBANK-FUTSTK-25Apr2024-0-FF";
    CHECK(read(dir / "fo-mode-m.csv") ==
          "instrument,nse_trades,matched,matched_before_divergence,differences,our_trades,our_trades_hash\n" + name +
              ",1,1,1,0,1," + hash({2, 1, 146'000, 550}) + "\n");
    // Order 1's rest: (side 1 = sell, price, id, quantity).
    CHECK(read(dir / "fo-book-end.csv") ==
          "instrument,resting_orders,book_hash\n" + name + ",1," + hash({1, 146'000, 1, 550}) + "\n");
    std::filesystem::remove_all(dir);
}

TEST_CASE("fnv: matches the published FNV-1a vector, least significant byte first") {
    // FNV-1a 64 of the one-byte string "a" is 0xaf63dc4c8601ec8c. fnv_mix(0x61) feeds
    // 0x61 and then seven zero bytes, so it must equal that hash continued by seven zeros.
    std::uint64_t expected = 0xaf63dc4c8601ec8cULL;
    for (int i = 0; i < 7; ++i) {
        expected *= 1'099'511'628'211ULL; // xor with a zero byte changes nothing
    }
    STATIC_REQUIRE(kFnvOffset == 0xcbf29ce484222325ULL);
    CHECK(fnv_mix(kFnvOffset, 0x61) == expected);
    CHECK(fnv_mix(kFnvOffset, 1) != fnv_mix(kFnvOffset, 1ULL << 56)); // byte order matters
}

TEST_CASE("engine log: a saved log loads back identical, and a foreign file is refused") {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(10, 2, Activity::Entry, Side::Buy, 4, 10'000);
    d.rm_trade(11, 2, 1, 4, 10'000);
    d.rm(1'000, 999'999, Activity::Entry, Side::Buy, 1, 5'000); // dropped: final jiffy
    const EngineLog log = record_engine_log(d.day, d.bhav);
    REQUIRE(log.expected_trades == 1);
    const auto path = std::filesystem::temp_directory_path() / "nse-engine-log-test.bin";
    save_engine_log(log, path);
    const EngineLog back = load_engine_log(path);
    CHECK(back.ticks == log.ticks);
    CHECK(back.expected_hashes == log.expected_hashes);
    CHECK(back.expected_trades == 1);
    REQUIRE(back.commands.size() == log.commands.size());
    CHECK(std::memcmp(back.commands.data(), log.commands.data(), log.commands.size() * sizeof(EngineCommand)) == 0);
    { std::ofstream(path) << "not a log"; }
    CHECK_THROWS(load_engine_log(path));
    std::filesystem::remove(path);
}
