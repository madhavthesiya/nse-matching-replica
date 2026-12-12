// mtbt_encode: publishes the engine's run on NSE's 10 Apr 2024 sample as an MTBT feed
// (Stage 4, PR 4.2), then checks the feed from its bytes alone (the "encoder check").
//
//   1. Replays Mode M's engine log and encodes what happened (feed/feed_builder.hpp).
//   2. Writes feed.mtbt (the packets, back to back) and cm_contract_stream_info.csv.
//   3. Decodes feed.mtbt from disk with a fresh BookBuilder and checks:
//      - every packet decodes; sequence numbers run 1, 2, 3, ... per stream; time never
//        goes backwards;
//      - after the opening book, every stock's book equals the engine's 09:15 book, and
//        its order count equals tests/golden/book-0915.csv;
//      - at the end, every stock's book equals the engine's final book.
// Exit status 0 only if every check passes.

#include "feed/feed_builder.hpp"
#include "mtbt/codec.hpp"
#include "mtbt/master.hpp"
#include "nse/day.hpp"
#include "nse/parse.hpp"
#include "replay/engine_log.hpp"
#include "replay/oracle.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

namespace fs = std::filesystem;
using namespace nse;
using namespace nse::data;

namespace {

struct Options {
    fs::path data_dir = default_data_dir();
    fs::path log_file;
    fs::path out_dir = "feed-out";
    fs::path golden = "tests/golden/book-0915.csv";
    int streams = 4;
};

int checks_failed = 0;

void check(bool ok, const std::string& what) {
    std::printf("  %-4s %s\n", ok ? "ok" : "FAIL", what.c_str());
    checks_failed += ok ? 0 : 1;
}

// The time of every regular-market event Mode M replayed, matched one to one with the
// log's EndEvent commands (same instrument, same activity) so a misalignment can't pass.
std::vector<Jiffies> event_times(const Day& day, const std::vector<BhavRow>& bhav,
                                 const std::vector<replay::EngineCommand>& commands) {
    replay::OracleReplay oracle(day, bhav);
    oracle.open();
    const std::vector<std::size_t>& events = oracle.regular_events();
    std::vector<Jiffies> times;
    times.reserve(events.size());
    for (const replay::EngineCommand& c : commands) {
        if (c.op != replay::EngineCommand::Op::EndEvent) {
            continue;
        }
        if (times.size() == events.size()) {
            throw std::runtime_error("the engine log has more events than Mode M replays");
        }
        const OrderEvent& e = day.orders[events[times.size()]];
        if (e.symbol != c.symbol || e.activity != c.activity) {
            throw std::runtime_error("the engine log's events do not line up with the day's");
        }
        times.push_back(e.time);
    }
    if (times.size() != events.size()) {
        throw std::runtime_error("the engine log has fewer events than Mode M replays");
    }
    return times;
}

std::map<std::string, std::size_t> golden_counts(const fs::path& file) {
    std::ifstream in(file);
    if (!in) {
        throw std::runtime_error("cannot read " + file.string());
    }
    std::map<std::string, std::size_t> out;
    std::string line;
    std::getline(in, line); // header: instrument,resting_orders,book_hash
    while (std::getline(in, line)) {
        std::stringstream fields(line);
        std::string name;
        std::string count;
        std::getline(fields, name, ',');
        std::getline(fields, count, ',');
        out[name] = std::stoul(count);
    }
    return out;
}

void write_file(const fs::path& path, const void* data, std::size_t size) {
    std::ofstream out(path, std::ios::binary);
    out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    if (!out) {
        throw std::runtime_error("cannot write " + path.string());
    }
}

std::vector<std::byte> read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::vector<std::byte> bytes(fs::file_size(path));
    in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!in) {
        throw std::runtime_error("cannot read " + path.string());
    }
    return bytes;
}

int run(const Options& opt) {
    const auto t0 = std::chrono::steady_clock::now();
    const DataFiles files = find_data_files(opt.data_dir);
    const Day day = load_day(files.orders, files.trades);
    const std::vector<BhavRow> bhav = load_bhavcopy(files.bhavcopy);
    const replay::EngineLog log =
        opt.log_file.empty() ? replay::record_engine_log(day, bhav) : replay::load_engine_log(opt.log_file);
    const std::vector<Jiffies> times = event_times(day, bhav, log.commands);
    if (log.ticks.size() != day.instruments.size()) {
        throw std::runtime_error("the engine log is for a different day");
    }

    // Tokens number the instruments alphabetically, which is unrelated to how busy they
    // are, and streams take contiguous blocks of tokens, as in the spec's example. (By
    // first appearance in the file, the busiest stocks would all land on stream 1.)
    const std::size_t n = day.instruments.size();
    std::vector<SymbolId> by_name(n);
    for (SymbolId s = 0; s < n; ++s) {
        by_name[s] = s;
    }
    std::sort(by_name.begin(), by_name.end(), [&](SymbolId a, SymbolId b) {
        return day.instruments.name(a) < day.instruments.name(b);
    });
    std::vector<std::int32_t> token_of_symbol(n);
    for (std::size_t i = 0; i < n; ++i) {
        token_of_symbol[by_name[i]] = static_cast<std::int32_t>(i) + 1;
    }
    const std::vector<std::int16_t> blocks = mtbt::block_streams(n, opt.streams);
    std::vector<std::int16_t> stream_of_token(n + 1, 0);
    std::copy(blocks.begin(), blocks.end(), stream_of_token.begin() + 1);

    // Market orders are never published (spec); Mode M gives them to the engine as IOCs.
    std::vector<OrderId> market_ids;
    for (const OrderEvent& e : day.orders) {
        if (e.market && e.activity == Activity::Entry) {
            market_ids.push_back(e.order_id);
        }
    }
    std::sort(market_ids.begin(), market_ids.end());
    market_ids.erase(std::unique(market_ids.begin(), market_ids.end()), market_ids.end());

    feed::FeedInput input;
    input.commands = log.commands;
    input.event_times = times;
    input.open_time = same_day_at(times.front(), 9, 15, 0);
    input.ticks = log.ticks;
    input.token_of_symbol = token_of_symbol;
    input.stream_of_token = stream_of_token;
    input.unpublished = market_ids;
    const feed::Feed f = feed::build_feed(input);

    mtbt::ContractMaster master;
    master.generated_at = static_cast<std::int32_t>(same_day_at(times.front(), 8, 0, 0) / kJiffiesPerSecond);
    for (std::size_t k = 0; k < n; ++k) {
        const Instrument& i = day.instruments.at(by_name[k]);
        const auto token = static_cast<std::int32_t>(k) + 1;
        master.contracts.push_back(mtbt::Contract{stream_of_token[static_cast<std::size_t>(token)], token, i.symbol, i.series});
    }
    fs::create_directories(opt.out_dir);
    write_file(opt.out_dir / "feed.mtbt", f.packets.data(), f.packets.size());
    const std::string csv = mtbt::format_contract_master(master);
    write_file(opt.out_dir / "cm_contract_stream_info.csv", csv.data(), csv.size());
    const auto t1 = std::chrono::steady_clock::now();

    const feed::FeedStats& st = f.stats;
    std::printf("MTBT feed from the engine's run on the sample (Mode M engine log)\n\n");
    std::printf("instruments %zu, streams %d, events %zu, commands %zu\n", n, opt.streams, st.events,
                log.commands.size());
    std::printf("messages %zu (%zu bytes): N %zu, M %zu, X %zu, T %zu\n", f.messages, f.packets.size(),
                st.new_orders, st.modifies, st.cancels, st.trades);
    std::printf("  opening book: %zu orders (N)\n", st.opening_orders);
    std::printf("  market orders entered, not published: %zu (of %zu in the day)\n", st.market_orders, market_ids.size());
    std::printf("  reconciling: %zu M (iceberg slices etc.), %zu N (resting market remainders), %zu X\n",
                st.reconcile_modify, st.reconcile_new, st.reconcile_cancel);
    std::printf("  re-syncs (Mode M copied NSE's book): %zu, sent as %zu X + %zu N\n", st.resyncs,
                st.resync_cancels, st.resync_orders);
    for (std::size_t s = 1; s < f.last_seq.size(); ++s) {
        std::printf("  stream %zu: %d messages\n", s, f.last_seq[s]);
    }
    std::printf("largest order id %llu (limit for an exact double: 2^53 = %llu)\n",
                static_cast<unsigned long long>(st.max_order_id),
                static_cast<unsigned long long>(mtbt::kMaxExactOrderId));
    std::printf("built and written in %.1f s\n\n",
                std::chrono::duration<double>(t1 - t0).count());

    // --- the encoder check: from the file's bytes alone ---------------------------------
    std::printf("encoder check (feed.mtbt decoded from disk into a fresh BookBuilder):\n");
    check(st.event_mismatches == 0, "while building: receiver book == engine book after every event (" +
                                        std::to_string(st.event_mismatches) + " differ)");
    const std::vector<std::byte> bytes = read_file(opt.out_dir / "feed.mtbt");
    feed::BookBuilder book{std::vector<std::int16_t>(stream_of_token)};
    std::vector<std::int32_t> seq(f.last_seq.size(), 0);
    std::size_t decoded = 0;
    std::size_t bad = 0;
    std::size_t out_of_order = 0;
    std::size_t time_backwards = 0;
    mtbt::Nanos last_time = 0;
    std::size_t open_diff = 0;
    std::size_t golden_diff = 0;
    const auto golden = golden_counts(opt.golden);
    auto check_open = [&] {
        for (SymbolId s = 0; s < n; ++s) {
            const std::int32_t t = token_of_symbol[s];
            open_diff += book.token_hash(t) != f.open_hash[s] || book.token_orders(t) != f.open_orders[s];
            const auto g = golden.find(day.instruments.name(s));
            golden_diff += book.token_orders(t) != (g == golden.end() ? 0 : g->second);
        }
    };
    std::span<const std::byte> rest(bytes);
    while (!rest.empty()) {
        if (decoded == f.opening_messages) {
            check_open();
        }
        const auto len = mtbt::next_packet_length(rest);
        mtbt::Packet p;
        if (!len || *len < static_cast<int>(mtbt::kSmallestPacket) || static_cast<std::size_t>(*len) > rest.size() ||
            mtbt::decode_packet(rest.first(static_cast<std::size_t>(*len)), p) != mtbt::DecodeError::Ok) {
            ++bad;
            break;
        }
        rest = rest.subspan(static_cast<std::size_t>(*len));
        ++decoded;
        const auto stream = static_cast<std::size_t>(p.header.stream_id);
        if (stream == 0 || stream >= seq.size() || p.header.seq != ++seq[stream]) {
            ++out_of_order;
        }
        std::visit(
            [&](const auto& m) {
                using T = std::decay_t<decltype(m)>;
                if constexpr (std::is_same_v<T, mtbt::OrderMsg> || std::is_same_v<T, mtbt::TradeMsg>) {
                    time_backwards += m.timestamp < last_time;
                    last_time = m.timestamp;
                    book.apply(m);
                }
            },
            p.body);
    }
    if (decoded == f.opening_messages) {
        check_open();
    }
    std::size_t final_diff = 0;
    for (SymbolId s = 0; s < n; ++s) {
        const std::int32_t t = token_of_symbol[s];
        final_diff += book.token_hash(t) != f.final_hash[s] || book.token_orders(t) != f.final_orders[s];
    }
    check(bad == 0 && decoded == f.messages,
          "every packet decodes: " + std::to_string(decoded) + " of " + std::to_string(f.messages));
    check(out_of_order == 0, "sequence numbers run 1, 2, 3, ... on every stream");
    check(time_backwards == 0, "timestamps never go backwards");
    check(open_diff == 0, "09:15 opening book: every stock equals the engine's (" + std::to_string(open_diff) +
                              " of " + std::to_string(n) + " differ)");
    check(golden_diff == 0, "09:15 opening book: order counts equal tests/golden/book-0915.csv (" +
                                std::to_string(golden_diff) + " differ)");
    check(final_diff == 0, "end of the sample: every stock equals the engine's final book (" +
                               std::to_string(final_diff) + " differ)");
    std::printf("  orders at the end: %zu; receiver counters: modify-as-new %zu, unknown trade sides %zu, "
                "unknown cancels %zu\n",
                book.orders(), book.counters().modify_as_new, book.counters().trade_side_unknown,
                book.counters().cancel_unknown);
    std::printf("\n%s\n", checks_failed == 0 ? "ALL CHECKS PASS" : "CHECKS FAILED");
    return checks_failed == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    Options opt;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--data-dir" && i + 1 < argc) {
            opt.data_dir = argv[++i];
        } else if (arg == "--log" && i + 1 < argc) {
            opt.log_file = argv[++i];
        } else if (arg == "--out" && i + 1 < argc) {
            opt.out_dir = argv[++i];
        } else if (arg == "--golden" && i + 1 < argc) {
            opt.golden = argv[++i];
        } else if (arg == "--streams" && i + 1 < argc) {
            opt.streams = std::stoi(argv[++i]);
        } else {
            std::fprintf(stderr,
                         "usage: %s [--data-dir DIR] [--log ENGINE_LOG] [--out DIR] [--streams N]\n"
                         "          [--golden tests/golden/book-0915.csv]\n",
                         argv[0]);
            return 2;
        }
    }
    try {
        return run(opt);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "mtbt_encode: %s\n", e.what());
        return 1;
    }
}
