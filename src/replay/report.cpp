#include "replay/report.hpp"

#include "nse/parse.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace nse::replay {

using namespace nse::data;

const char* to_string(ReportCategory c) {
    switch (c) {
    case ReportCategory::InferredRule: return "inferred_rule_not_reproduced";
    case ReportCategory::DataBoundary: return "data_boundary";
    case ReportCategory::EngineBug: return "engine_bug";
    case ReportCategory::Unexplained: return "unexplained";
    }
    return "?";
}

ReportCategory category_of(MismatchClass c) {
    switch (c) {
    case MismatchClass::SelfTrade:
    case MismatchClass::SelfTradeIncoming:
        return ReportCategory::InferredRule; // needs client IDs: docs/rules/self-trade-prevention.md
    default:
        return ReportCategory::Unexplained; // the other classes only say where it happened
    }
}

namespace {

// A small JSON writer: objects and arrays nest, commas are handled by the writer.
class Json {
public:
    Json& begin_object(const char* key = nullptr) { return open(key, '{'); }
    Json& begin_array(const char* key = nullptr) { return open(key, '['); }
    Json& end_object() { return close('}'); }
    Json& end_array() { return close(']'); }

    Json& field(const char* key, const std::string& v) { return raw(key, quote(v)); }
    Json& field(const char* key, const char* v) { return raw(key, quote(v)); }
    Json& field(const char* key, bool v) { return raw(key, v ? "true" : "false"); }
    Json& field(const char* key, std::size_t v) { return raw(key, std::to_string(v)); }
    Json& field(const char* key, long long v) { return raw(key, std::to_string(v)); }
    Json& value(const std::string& v) { return raw(nullptr, quote(v)); }
    Json& raw(const char* key, const std::string& text) {
        separate(key);
        out_ += text;
        return *this;
    }
    const std::string& str() const { return out_; }

private:
    Json& open(const char* key, char bracket) {
        separate(key);
        out_ += bracket;
        first_.push_back(true);
        return *this;
    }
    Json& close(char bracket) {
        first_.pop_back();
        out_ += '\n';
        indent();
        out_ += bracket;
        return *this;
    }
    void separate(const char* key) {
        if (!first_.empty()) {
            if (!first_.back()) {
                out_ += ',';
            }
            first_.back() = false;
            out_ += '\n';
            indent();
        }
        if (key != nullptr) {
            out_ += quote(key);
            out_ += ": ";
        }
    }
    void indent() { out_.append(2 * first_.size(), ' '); }
    static std::string quote(const std::string& s) {
        std::string q = "\"";
        for (const char c : s) {
            if (c == '"' || c == '\\') {
                q += '\\';
                q += c;
            } else if (static_cast<unsigned char>(c) < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(c));
                q += buf;
            } else {
                q += c;
            }
        }
        return q + "\"";
    }

    std::string out_;
    std::vector<bool> first_;
};

long long ll(Qty q) { return static_cast<long long>(q); }

std::string hex(std::uint64_t h) {
    char buf[20];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h));
    return buf;
}

std::ofstream open_csv(const std::filesystem::path& path, const char* header) {
    std::ofstream f(path);
    if (!f) {
        throw std::runtime_error("cannot write " + path.string());
    }
    f << header << '\n';
    return f;
}

// One row per instrument with NSE trades or ours (tests/golden/README.md).
void write_mode_m_csv(const Day& day, const MatchingReport& m, const std::filesystem::path& path) {
    auto out = open_csv(path, "instrument,nse_trades,matched,matched_before_divergence,differences,our_trades,"
                              "our_trades_hash");
    for (SymbolId s = 0; s < m.instruments.size(); ++s) {
        const InstrumentResult& x = m.instruments[s];
        if (x.nse_trades != 0 || x.our_trades != 0) {
            out << day.instruments.name(s) << ',' << x.nse_trades << ',' << x.trades_matched << ','
                << x.trades_matched_before_divergence << ',' << x.differences << ',' << x.our_trades << ','
                << hex(x.our_trades_hash) << '\n';
        }
    }
}

void kind_block(Json& j, const char* key, const MatchingReport& m, TradeKind k) {
    const auto i = static_cast<std::size_t>(k);
    j.begin_object(key)
        .field("description", to_string(k))
        .field("nse_trades", m.nse_trades_by_kind[i])
        .field("matched", m.trades_matched_by_kind[i])
        .field("matched_before_divergence", m.trades_matched_before_divergence_by_kind[i])
        .end_object();
}

// Per category: events, NSE trades and quantity in them, instruments affected.
struct Totals {
    std::size_t events = 0;
    std::size_t trades = 0;
    Qty qty = 0;
    std::vector<SymbolId> instruments;
};

std::array<Totals, 4> totals_by_category(const MatchingReport& m) {
    std::array<Totals, 4> by_category{};
    for (std::size_t c = 0; c < m.by_class.size(); ++c) {
        Totals& t = by_category[static_cast<std::size_t>(category_of(static_cast<MismatchClass>(c)))];
        t.events += m.by_class[c];
        t.trades += m.trades_by_class[c];
        t.qty += m.qty_by_class[c];
        for (const SymbolId s : m.instruments_by_class[c]) {
            if (std::find(t.instruments.begin(), t.instruments.end(), s) == t.instruments.end()) {
                t.instruments.push_back(s);
            }
        }
    }
    return by_category;
}

std::size_t engine_bugs_of(const MatchingReport& m) {
    return m.engine_rejections + m.invariant_failures + m.resync_bad_slices;
}

// Mode M's counts shared by both segments (the "mode_m" object, without its closing brace).
void mode_m_fields(Json& j, const MatchingReport& m) {
    j.begin_object("mode_m")
        .field("nse_trades", m.nse_trades)
        .field("nse_qty", ll(m.nse_qty))
        .field("trades_matched_before_divergence", m.trades_matched_before_divergence)
        .field("qty_matched_before_divergence", ll(m.qty_matched_before_divergence))
        .field("trades_matched", m.trades_matched)
        .field("qty_matched", ll(m.qty_matched))
        .field("instruments_traded", m.instruments_traded)
        .field("instruments_never_diverged", m.instruments_never_diverged)
        .field("events", m.events)
        .field("events_matched", m.events_matched)
        .field("self_trade_preventions_applied", m.self_trade_events)
        .field("market_orders_protected", m.market_orders_protected);
}

// The "categories" object and the "differences" array.
void categories_and_differences(Json& j, const Day& day, const OracleReport& o, const MatchingReport& m) {
    const std::array<Totals, 4> by_category = totals_by_category(m);
    const std::size_t engine_bugs = engine_bugs_of(m);
    j.begin_object("categories");
    for (const ReportCategory c : {ReportCategory::InferredRule, ReportCategory::Unexplained}) {
        const Totals& t = by_category[static_cast<std::size_t>(c)];
        j.begin_object(to_string(c))
            .field("events", t.events)
            .field("nse_trades", t.trades)
            .field("nse_qty", ll(t.qty));
        j.begin_array("instruments");
        for (const SymbolId s : t.instruments) {
            j.value(day.instruments.name(s));
        }
        j.end_array();
        j.begin_array("by_class");
        for (std::size_t k = 0; k < m.by_class.size(); ++k) {
            if (category_of(static_cast<MismatchClass>(k)) == c && m.by_class[k] > 0) {
                j.begin_object()
                    .field("class", to_string(static_cast<MismatchClass>(k)))
                    .field("events", m.by_class[k])
                    .field("nse_trades", m.trades_by_class[k])
                    .end_object();
            }
        }
        j.end_array().end_object();
    }
    j.begin_object(to_string(ReportCategory::DataBoundary))
        .field("description", "the sample ends inside its final jiffy; those events and their trades are dropped")
        .field("events_dropped", o.rm_events_final_jiffy)
        .field("nse_trades_dropped", o.rm_trades_boundary)
        .end_object();
    j.begin_object(to_string(ReportCategory::EngineBug))
        .field("engine_rejections", m.engine_rejections)
        .field("invariant_failures", m.invariant_failures)
        .field("resync_bad_slices", m.resync_bad_slices)
        .field("total", engine_bugs)
        .end_object();
    j.end_object();

    j.begin_array("differences");
    for (const MatchingReport::Difference& d : m.differences) {
        j.begin_object()
            .field("category", to_string(category_of(d.cls)))
            .field("class", to_string(d.cls))
            .field("what", d.what)
            .end_object();
    }
    j.end_array();
}

// The F&O sample as one object: the same criteria as CM where they apply (no pre-open,
// so no S3/S4), plus the multi-leg rule's check (docs/rules/multi-leg-orders.md).
void fo_object(Json& j, const FoReplicationRun& run) {
    const OracleReport& o = run.oracle;
    const MatchingReport& m = run.matching;
    const std::size_t engine_bugs = engine_bugs_of(m);
    const std::size_t unexplained =
        totals_by_category(m)[static_cast<std::size_t>(ReportCategory::Unexplained)].events;
    const auto plain = static_cast<std::size_t>(TradeKind::Plain);

    j.begin_object("fo");
    j.begin_object("data")
        .field("sample", "NSE F&O order and trade log, 10 Apr 2024, one of NSE's split files: 28 stock "
                         "underlyings, no index contracts, 09:15:00 to 09:15:12")
        .field("regular_market_window_end", format_time_of_day(o.window_end))
        .field("contracts", run.day.instruments.size())
        .field("order_events", run.day.orders.size())
        .field("trade_events", run.day.trades.size())
        .end_object();
    j.begin_object("rules")
        .field("self_trade_prevention", run.rules.self_trade_prevention)
        .field("market_protection", run.rules.market_protection_fo)
        .field("multi_leg", run.rules.multi_leg)
        .field("disclosed_quantity", "ignored (not an iceberg in F&O)")
        .field("spread_orders", "kept out of the books")
        .end_object();

    j.begin_object("criteria");
    j.begin_object("S2").field("check", "Mode O: NSE's own trades applied to our books")
        .field("failures", o.s2_failures()).field("pass", o.s2_failures() == 0).end_object();
    j.begin_object("S3").field("check", "auction price").field("status", "none: no pre-open in F&O").end_object();
    j.begin_object("S4").field("check", "auction fills").field("status", "none: no pre-open in F&O").end_object();
    j.begin_object("S5").field("check", "continuous trading, trade by trade (with re-sync)");
    kind_block(j, "plain", m, TradeKind::Plain);
    kind_block(j, "stop_loss", m, TradeKind::StopLoss);
    kind_block(j, "multi_leg", m, TradeKind::MultiLeg);
    j.field("pass", m.trades_matched_by_kind[plain] == m.nse_trades_by_kind[plain])
        .field("every_gap_explained", unexplained == 0)
        .end_object();
    j.begin_object("S6").field("check", "every difference classified; zero engine bugs")
        .field("engine_bug", engine_bugs).field("unexplained", unexplained)
        .field("pass", engine_bugs == 0).end_object();
    j.begin_object("S7").field("check", "speed").field("status", "not measured in this report").end_object();
    j.end_object();

    j.begin_object("multi_leg_rule")
        .field("check", "Mode O: every 2-leg and 3-leg order against the rule in "
                        "docs/rules/multi-leg-orders.md, with NSE's own fills")
        .field("orders", o.multi_leg_orders)
        .field("traded_every_unit", o.multi_leg_full)
        .field("traded_some_units", o.multi_leg_partial)
        .field("traded_nothing",
               o.multi_leg_orders - o.multi_leg_full - o.multi_leg_partial - o.multi_leg_rule_failures)
        .field("not_independent_legs", o.multi_leg_not_independent)
        .field("decided_by_whole_lots", o.multi_leg_lot_decided)
        .field("rule_failures", o.multi_leg_rule_failures)
        .field("pass", o.multi_leg_rule_failures == 0)
        .end_object();

    mode_m_fields(j, m);
    j.field("multi_leg_orders", m.multi_leg_orders)
        .field("multi_leg_orders_traded", m.multi_leg_orders_traded)
        .field("spread_events", m.spread_events)
        .end_object();
    categories_and_differences(j, run.day, o, m);
    j.end_object();
}

} // namespace

std::string replication_json(const ReplicationRun& run, const std::string& machine_json,
                             const FoReplicationRun* fo) {
    const OracleReport& o = run.oracle;
    const AuctionReport& a = run.auction;
    const MatchingReport& m = run.matching;

    const std::size_t engine_bugs = engine_bugs_of(m);
    const std::size_t unexplained =
        totals_by_category(m)[static_cast<std::size_t>(ReportCategory::Unexplained)].events;
    const auto plain = static_cast<std::size_t>(TradeKind::Plain);

    Json j;
    j.begin_object();
    j.field("kind", "replication");
    j.begin_object("data")
        .field("sample", "NSE CM order and trade log, 10 Apr 2024, 09:00 to 09:15:12")
        .field("regular_market_window_end", format_time_of_day(o.window_end))
        .field("instruments", run.day.instruments.size())
        .field("order_events", run.day.orders.size())
        .field("trade_events", run.day.trades.size())
        .end_object();
    j.begin_object("rules")
        .field("self_trade_prevention", run.rules.self_trade_prevention)
        .field("market_protection_pct", ll(run.rules.market_protection_pct))
        .field("market_protection_min_paise", ll(run.rules.market_protection_min))
        .field("auction_market_orders", a.chosen_rule)
        .end_object();

    j.begin_object("criteria");
    j.begin_object("S2").field("check", "Mode O: NSE's own trades applied to our books")
        .field("failures", o.s2_failures()).field("pass", o.s2_failures() == 0).end_object();
    j.begin_object("S3").field("check", "auction price")
        .field("nse_auctions", a.nse_auctions).field("price_match", a.price_match)
        .field("bhav_open_checked", a.bhav_open_checked).field("bhav_open_match", a.bhav_open_match)
        .field("failures", a.s3_failures()).field("pass", a.s3_failures() == 0).end_object();
    j.begin_object("S4").field("check", "auction fills")
        .field("orders_filled_nse", a.orders_filled_nse).field("order_qty_match", a.order_qty_match)
        .field("fill_lists_compared", a.fill_lists_compared).field("fill_lists_exact", a.fill_lists_exact)
        .field("book_at_0915_identical", a.book_at_open_identical)
        .field("failures", a.s4_failures()).field("pass", a.s4_failures() == 0).end_object();
    j.begin_object("S5").field("check", "continuous trading, trade by trade (with re-sync)");
    kind_block(j, "plain", m, TradeKind::Plain);
    kind_block(j, "iceberg", m, TradeKind::Iceberg);
    kind_block(j, "stop_loss", m, TradeKind::StopLoss);
    j.field("pass", m.trades_matched_by_kind[plain] == m.nse_trades_by_kind[plain])
        .field("every_gap_explained", unexplained == 0)
        .end_object();
    j.begin_object("S6").field("check", "every difference classified; zero engine bugs")
        .field("engine_bug", engine_bugs).field("unexplained", unexplained)
        .field("pass", engine_bugs == 0).end_object();
    j.begin_object("S7").field("check", "speed").field("status", "not measured in this report").end_object();
    j.end_object();

    mode_m_fields(j, m);
    j.end_object();
    categories_and_differences(j, run.day, o, m);

    if (fo != nullptr) {
        fo_object(j, *fo);
    }
    if (!machine_json.empty()) {
        j.raw("machine", machine_json);
    }
    j.end_object();
    return j.str() + "\n";
}

void write_golden(const ReplicationRun& run, const std::filesystem::path& dir) {
    std::filesystem::create_directories(dir);
    const auto name = [&](SymbolId s) { return run.day.instruments.name(s); };

    auto auction = open_csv(dir / "auction.csv", "instrument,price,volume,fills,fills_hash");
    for (SymbolId s = 0; s < run.auction.instruments.size(); ++s) {
        const InstrumentAuction& x = run.auction.instruments[s];
        if (x.price != 0 || x.fills != 0) {
            auction << name(s) << ',' << x.price << ',' << x.volume << ',' << x.fills << ',' << hex(x.fills_hash)
                    << '\n';
        }
    }

    auto book = open_csv(dir / "book-0915.csv", "instrument,resting_orders,book_hash");
    for (SymbolId s = 0; s < run.oracle.book_hash_at_open_by_instrument.size(); ++s) {
        if (run.oracle.resting_at_open_by_instrument[s] != 0) {
            book << name(s) << ',' << run.oracle.resting_at_open_by_instrument[s] << ','
                 << hex(run.oracle.book_hash_at_open_by_instrument[s]) << '\n';
        }
    }

    write_mode_m_csv(run.day, run.matching, dir / "mode-m.csv");
}

void write_fo_golden(const FoReplicationRun& run, const std::filesystem::path& dir) {
    std::filesystem::create_directories(dir);
    write_mode_m_csv(run.day, run.matching, dir / "fo-mode-m.csv");

    auto book = open_csv(dir / "fo-book-end.csv", "instrument,resting_orders,book_hash");
    for (SymbolId s = 0; s < run.oracle.book_hash_at_end_by_instrument.size(); ++s) {
        if (run.oracle.resting_at_end_by_instrument[s] != 0) {
            book << run.day.instruments.name(s) << ',' << run.oracle.resting_at_end_by_instrument[s] << ','
                 << hex(run.oracle.book_hash_at_end_by_instrument[s]) << '\n';
        }
    }
}

} // namespace nse::replay
