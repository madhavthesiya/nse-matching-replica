// mtbt_receiver: receives an MTBT feed over UDP multicast and rebuilds the book (Stage 4,
// Version A: one thread, busy-polling). See src/net/receiver.hpp.
//
//   mtbt_receiver --master ~/scratch/feed/cm_contract_stream_info.csv
//                 --verify ~/scratch/feed/feed.mtbt
//
// With --verify, it stops as soon as every stream is complete, then checks the book after
// every message against the feed file (src/net/verify.hpp). Exit status 0 only if the run is
// complete (and, with --verify, every check passes).
// With --pipeline, Version B: a receiving thread feeds the applying thread through an SPSC
// ring; --rx-cpu and --apply-cpu pin them.
// With --snapshot-behind N (and --recovery-port), a stream that joined late or fell N
// messages behind loads a snapshot instead of asking for every tick.
// --read recv|recvmmsg[:BATCH] and --wait busy|block choose how the sockets are read
// (src/net/socket_reader.hpp); scripts/latency_run.sh compares them.
//
// Two lines for scripts: "summary:" (fields in a fixed order: scripts/loss_sweep.sh reads
// them by position; add new fields to "perf:" instead) and "perf:" (key=value).

#include "mtbt/master.hpp"
#include "net/feed_file.hpp"
#include "net/receiver.hpp"
#include "net/verify.hpp"

#include <cstdio>
#include <fstream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>

using namespace nse;
using namespace nse::net;

namespace {

std::vector<std::int16_t> load_master(const std::string& path) {
    std::ifstream in(path);
    if (!in) {
        throw std::runtime_error("cannot open " + path);
    }
    std::stringstream text;
    text << in.rdbuf();
    std::string error;
    const std::optional<mtbt::ContractMaster> master = mtbt::parse_contract_master(text.str(), &error);
    if (!master) {
        throw std::runtime_error(path + ": " + error);
    }
    std::int32_t max_token = 0;
    for (const mtbt::Contract& c : master->contracts) {
        max_token = std::max(max_token, c.token);
    }
    std::vector<std::int16_t> stream_of_token(static_cast<std::size_t>(max_token) + 1, 0);
    for (const mtbt::Contract& c : master->contracts) {
        stream_of_token[static_cast<std::size_t>(c.token)] = c.stream_id;
    }
    return stream_of_token;
}

void print_latency(const char* name, const timing::Histogram& h) {
    if (h.count() == 0) {
        return;
    }
    std::printf("  %-28s n %zu  p50 %.1f  p90 %.1f  p99 %.1f  p99.9 %.1f  max %.1f us\n", name,
                static_cast<std::size_t>(h.count()), static_cast<double>(h.percentile(50)) / 1e3,
                static_cast<double>(h.percentile(90)) / 1e3, static_cast<double>(h.percentile(99)) / 1e3,
                static_cast<double>(h.percentile(99.9)) / 1e3, static_cast<double>(h.percentile(100)) / 1e3);
}

} // namespace

int main(int argc, char** argv) {
    std::string master_path = "feed-out/cm_contract_stream_info.csv";
    std::string verify_path;
    ReceiverConfig config;
    config.send_times = "/dev/shm/nse-mtbt-send-times";
    try {
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            const bool more = i + 1 < argc;
            if (arg == "--master" && more) {
                master_path = argv[++i];
            } else if (arg == "--verify" && more) {
                verify_path = argv[++i];
            } else if (arg == "--lines" && more) {
                const std::string lines = argv[++i];
                config.line_a = lines.find('a') != std::string::npos;
                config.line_b = lines.find('b') != std::string::npos;
            } else if (arg == "--rcvbuf" && more) {
                config.rcvbuf = std::stoi(argv[++i]);
            } else if (arg == "--ring" && more) {
                config.ring = std::stoul(argv[++i]);
            } else if (arg == "--idle-ms" && more) {
                config.idle_exit = std::stoll(argv[++i]) * 1'000'000;
            } else if (arg == "--start-timeout-s" && more) {
                config.start_timeout = std::stoll(argv[++i]) * 1'000'000'000;
            } else if (arg == "--send-times" && more) {
                config.send_times = argv[++i];
            } else if (arg == "--no-send-times") {
                config.send_times.clear();
            } else if (arg == "--interface" && more) {
                config.addresses.interface = argv[++i];
            } else if (arg == "--recovery-port" && more) {
                config.recovery_port = static_cast<std::uint16_t>(std::stoi(argv[++i]));
            } else if (arg == "--gap-timeout-us" && more) {
                config.recovery.gap_timeout = std::stoll(argv[++i]) * 1'000;
            } else if (arg == "--pipeline") {
                config.pipeline = true;
            } else if (arg == "--pipeline-ring" && more) {
                config.pipeline_ring = static_cast<std::size_t>(std::stoull(argv[++i]));
            } else if (arg == "--rx-cpu" && more) {
                config.rx_cpu = std::stoi(argv[++i]);
            } else if (arg == "--apply-cpu" && more) {
                config.apply_cpu = std::stoi(argv[++i]);
            } else if (arg == "--max-run-s" && more) {
                config.max_run = static_cast<std::int64_t>(std::stod(argv[++i]) * 1e9);
            } else if (arg == "--snapshot-behind" && more) {
                config.snapshot_behind = static_cast<std::int32_t>(std::stol(argv[++i]));
            } else if (arg == "--read" && more) {
                const std::string read = argv[++i];
                if (read == "recv") {
                    config.read_call = ReadCall::Recv;
                } else if (read.rfind("recvmmsg", 0) == 0 && (read.size() == 8 || read[8] == ':')) {
                    config.read_call = ReadCall::Recvmmsg;
                    if (read.size() > 8) {
                        config.read_batch = static_cast<std::size_t>(std::stoul(read.substr(9)));
                    }
                } else {
                    throw std::invalid_argument("bad --read: " + read + " (recv or recvmmsg[:BATCH])");
                }
            } else if (arg == "--wait" && more) {
                const std::string wait = argv[++i];
                if (wait == "busy") {
                    config.wait = WaitMode::BusyPoll;
                } else if (wait == "block") {
                    config.wait = WaitMode::Block;
                } else {
                    throw std::invalid_argument("bad --wait: " + wait + " (busy or block)");
                }
            } else {
                std::fprintf(stderr,
                             "usage: %s [--master CSV] [--verify FEED] [--lines ab|a|b] [--rcvbuf BYTES]\n"
                             "          [--ring N] [--idle-ms MS] [--start-timeout-s S] [--max-run-s S]\n"
                             "          [--send-times PATH | --no-send-times] [--interface ADDR]\n"
                             "          [--recovery-port PORT [--gap-timeout-us US] [--snapshot-behind N]]\n"
                             "          [--pipeline [--pipeline-ring N] [--rx-cpu CPU] [--apply-cpu CPU]]\n"
                             "          [--read recv|recvmmsg[:BATCH]] [--wait busy|block]\n",
                             argv[0]);
                return 2;
            }
        }
        config.stream_of_token = load_master(master_path);
        std::optional<FeedFile> feed;
        if (!verify_path.empty()) {
            feed.emplace(FeedFile::load(verify_path));
            config.record_states = true;
            config.expect_last_seq.assign(static_cast<std::size_t>(feed->streams()) + 1, 0);
            for (std::int16_t s = 1; s <= feed->streams(); ++s) {
                config.expect_last_seq[static_cast<std::size_t>(s)] = feed->last_seq(s);
            }
        }
        const std::vector<std::int16_t> stream_of_token = config.stream_of_token;
        Receiver receiver(config);
        std::printf("mtbt_receiver: listening on line%s %s%s; Version %s; %s", config.line_a && config.line_b ? "s" : "",
                    config.line_a ? "A" : "", config.line_b ? "B" : "", config.pipeline ? "B (two threads)" : "A",
                    to_string(config.read_call));
        if (config.read_call == ReadCall::Recvmmsg) {
            std::printf(" (batch %zu)", config.read_batch);
        }
        std::printf(", %s\n", to_string(config.wait));
        std::fflush(stdout);
        const ReceiverReport report = receiver.run();

        std::printf("  receive buffer granted: %d bytes\n", report.rcvbuf_granted);
        std::printf("  datagrams: line A %zu, line B %zu; decode errors %zu, wrong stream %zu, unexpected %zu\n",
                    report.datagrams[0], report.datagrams[1], report.decode_errors, report.wrong_stream,
                    report.unexpected);
        if (config.pipeline) {
            std::printf("  ring: %zu slots, found full %zu times; CPUs: receiving %d, applying %d (-1: not pinned)\n",
                        config.pipeline_ring, report.ring_full, config.rx_cpu, config.apply_cpu);
        }
        std::printf("  kernel drops (receive buffer full): line A %llu, line B %llu\n",
                    static_cast<unsigned long long>(report.kernel_drops[0]),
                    static_cast<unsigned long long>(report.kernel_drops[1]));
        std::printf("  applied %zu messages in %.3f s; book holds %zu orders\n", report.applied(),
                    static_cast<double>(report.elapsed_ns) / 1e9, receiver.book().orders());
        const ReadCounters& rd = report.reads;
        std::printf("  reads: %zu system calls (%zu found nothing) for %zu datagrams; %zu waits (%zu timed out); "
                    "CPU %.3f s (%.2f cores)\n",
                    rd.calls, rd.empty, rd.datagrams, rd.waits, rd.timeouts,
                    static_cast<double>(report.cpu_ns) / 1e9,
                    report.elapsed_ns > 0 ? static_cast<double>(report.cpu_ns) / static_cast<double>(report.elapsed_ns)
                                          : 0.0);
        for (std::size_t s = 1; s < report.streams.size(); ++s) {
            const StreamReport& r = report.streams[s];
            std::printf("  stream %zu: through seq %d (known %d); next %zu, held %zu (peak %zu), duplicates %zu, "
                        "too far %zu; heartbeats %zu; gaps %zu (longest %.1f us)%s\n",
                        s, r.applied_through, r.highest_known, r.sequencer.next, r.sequencer.held,
                        r.sequencer.held_peak, r.sequencer.duplicates, r.sequencer.too_far, r.heartbeats, r.gaps,
                        static_cast<double>(r.gap_ns_max) / 1e3, r.gap_open ? "  STUCK at a gap" : "");
            if (config.recovery_port != 0) {
                std::printf("    recovery: %zu requests (%zu refused, %zu failed), %zu packets, %zu messages "
                            "first received this way\n",
                            r.recovery.requests, r.recovery.refused, r.recovery.failed, r.recovery.packets,
                            r.recovered);
            }
            if (r.snapshots_loaded + r.snapshots_stale > 0) {
                std::printf("    snapshots: %zu loaded (%zu stale, ignored), %zu messages skipped:",
                            r.snapshots_loaded, r.snapshots_stale, r.skipped);
                for (const auto& [first, last] : r.skipped_ranges) {
                    std::printf(" %d-%d", first, last);
                }
                std::printf("\n");
            }
        }
        const feed::BookCounters& b = report.book;
        std::printf("  book: modify-as-new %zu, cancel-unknown %zu, trade side unknown %zu, zero %zu, bad token %zu\n",
                    b.modify_as_new, b.cancel_unknown, b.trade_side_unknown, b.trade_side_zero, b.bad_token);
        print_latency("send -> first copy received", report.first_copy_ns);
        print_latency("send -> applied to the book", report.applied_ns);
        bool ok = report.complete;
        std::printf("  complete: %s\n", report.complete ? "yes" : "NO");
        VerifyResult v;
        if (feed) {
            v = verify_run(*feed, stream_of_token, report, receiver.book());
            std::printf("  verify: %zu states checked, %zu mismatched, %zu missing, %zu skipped by snapshots; "
                        "%zu instruments, %zu differ; orders %zu vs %zu\n",
                        v.states_checked, v.state_mismatches, v.states_missing, v.states_skipped, v.tokens_checked,
                        v.token_mismatches, v.receiver_orders, v.reference_orders);
            if (!v.ok()) {
                std::printf("  first difference: stream %d seq %d\n", v.first_bad_stream, v.first_bad_seq);
            }
            std::printf("  verify: %s\n", v.ok() ? "PASS" : "FAIL");
            ok = ok && v.ok();
        }
        // One line for scripts (scripts/loss_sweep.sh): totals over all streams.
        std::size_t requests = 0, refused = 0, failed = 0, recovered = 0, loaded = 0, stale = 0, skipped = 0;
        for (std::size_t s = 1; s < report.streams.size(); ++s) {
            const StreamReport& r = report.streams[s];
            requests += r.recovery.requests;
            refused += r.recovery.refused;
            failed += r.recovery.failed;
            recovered += r.recovered;
            loaded += r.snapshots_loaded;
            stale += r.snapshots_stale;
            skipped += r.skipped;
        }
        const auto us = [&](double p) {
            return report.applied_ns.count() > 0 ? static_cast<double>(report.applied_ns.percentile(p)) / 1e3 : 0.0;
        };
        std::printf("summary: complete=%d verify=%s applied=%zu requests=%zu refused=%zu failed=%zu recovered=%zu "
                    "snapshots=%zu stale=%zu skipped=%zu kernel_drops=%llu p50_us=%.1f p99_us=%.1f p999_us=%.1f "
                    "max_us=%.1f elapsed_s=%.3f\n",
                    report.complete ? 1 : 0, !feed ? "none" : (v.ok() ? "pass" : "fail"), report.applied(), requests,
                    refused, failed, recovered, loaded, stale, skipped,
                    static_cast<unsigned long long>(report.kernel_drops[0] + report.kernel_drops[1]), us(50), us(99),
                    us(99.9), us(100), static_cast<double>(report.elapsed_ns) / 1e9);
        const auto fc_us = [&](double p) {
            return report.first_copy_ns.count() > 0 ? static_cast<double>(report.first_copy_ns.percentile(p)) / 1e3
                                                    : 0.0;
        };
        std::printf("perf: version=%s read=%s batch=%zu wait=%s fc_p50_us=%.1f fc_p99_us=%.1f fc_p999_us=%.1f "
                    "fc_max_us=%.1f calls=%zu empty=%zu datagrams=%zu waits=%zu timeouts=%zu cpu_s=%.3f ring_full=%zu "
                    "rcvbuf=%d\n",
                    config.pipeline ? "B" : "A", to_string(config.read_call),
                    config.read_call == ReadCall::Recvmmsg ? config.read_batch : std::size_t{1}, to_string(config.wait),
                    fc_us(50), fc_us(99), fc_us(99.9), fc_us(100), rd.calls, rd.empty, rd.datagrams, rd.waits,
                    rd.timeouts, static_cast<double>(report.cpu_ns) / 1e9, report.ring_full, report.rcvbuf_granted);
        return ok ? 0 : 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "mtbt_receiver: %s\n", e.what());
        return 1;
    }
}
