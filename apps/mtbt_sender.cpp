// mtbt_sender: sends a feed file (from mtbt_encode) over UDP multicast in NSE's MTBT format,
// on two lines with line B delayed, with optional pacing and fault injection (Stage 4).
// See src/net/sender.hpp. Start mtbt_receiver first: multicast is not stored for latecomers.
//
//   mtbt_sender --feed ~/scratch/feed/feed.mtbt --pace rate:200000
//               --faults-a drop=0.01,burst=0.001x8,dup=0.005,reorder=0.005x3,seed=7
//
// Faults (per line): drop=P, burst=PxLENGTH, dup=P, reorder=PxDEPTH, seed=N.
// Pace: max | rate:MSGS_PER_SEC | realtime:SPEED (gaps over --max-gap-ms are cut).
// With --recovery-port, a tick-recovery server (src/net/recovery_server.hpp) runs alongside,
// resending only what the lines have carried, and keeps serving --serve-ms after the end.
// It also serves snapshots, refreshed every --snapshot-interval-ms of exchange time
// (default 30,000, as NSE does; 0 turns the snapshot service off).

#include "net/recovery_server.hpp"
#include "net/sender.hpp"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

using namespace nse::net;

namespace {

double number(const std::string& text, const std::string& what) {
    std::size_t used = 0;
    const double v = std::stod(text, &used);
    if (used != text.size()) {
        throw std::invalid_argument("bad " + what + ": " + text);
    }
    return v;
}

FaultConfig parse_faults(const std::string& spec, std::uint64_t default_seed) {
    FaultConfig f;
    f.seed = default_seed;
    std::size_t at = 0;
    while (at < spec.size()) {
        std::size_t end = spec.find(',', at);
        end = end == std::string::npos ? spec.size() : end;
        const std::string item = spec.substr(at, end - at);
        at = end + 1;
        const std::size_t eq = item.find('=');
        if (eq == std::string::npos) {
            throw std::invalid_argument("bad fault item: " + item);
        }
        const std::string key = item.substr(0, eq);
        std::string value = item.substr(eq + 1);
        std::string second;
        if (const std::size_t x = value.find('x'); x != std::string::npos) {
            second = value.substr(x + 1);
            value = value.substr(0, x);
        }
        if (key == "drop") {
            f.drop = number(value, key);
        } else if (key == "burst") {
            f.burst_start = number(value, key);
            f.burst_length = second.empty() ? 8 : static_cast<int>(number(second, key));
        } else if (key == "dup") {
            f.duplicate = number(value, key);
        } else if (key == "reorder") {
            f.reorder = number(value, key);
            f.reorder_depth = second.empty() ? 3 : static_cast<int>(number(second, key));
        } else if (key == "seed") {
            f.seed = static_cast<std::uint64_t>(number(value, key));
        } else {
            throw std::invalid_argument("unknown fault: " + key);
        }
    }
    return f;
}

PaceConfig parse_pace(const std::string& spec, double max_gap_ms) {
    PaceConfig p;
    p.max_gap = static_cast<std::int64_t>(max_gap_ms * 1e6);
    if (spec == "max") {
        p.mode = PaceMode::Max;
    } else if (spec.rfind("rate:", 0) == 0) {
        p.mode = PaceMode::Rate;
        p.rate = number(spec.substr(5), "rate");
    } else if (spec.rfind("realtime:", 0) == 0) {
        p.mode = PaceMode::RealTime;
        p.speed = number(spec.substr(9), "speed");
    } else {
        throw std::invalid_argument("bad pace: " + spec);
    }
    return p;
}

void print_line(const char* name, const LineStats& l) {
    std::printf("  line %s: sent %zu, dropped %zu, burst-dropped %zu, duplicated %zu, reordered %zu, "
                "send errors %zu, heartbeats %zu\n",
                name, l.sent, l.dropped, l.burst_dropped, l.duplicated, l.reordered, l.send_errors, l.heartbeats);
}

} // namespace

int main(int argc, char** argv) {
    std::string feed_path = "feed-out/feed.mtbt";
    std::string pace = "max";
    double max_gap_ms = 100;
    std::string faults_a;
    std::string faults_b;
    std::string fault_log;
    int recovery_port = 0;
    double serve_ms = 3'000;
    double snapshot_interval_ms = 30'000; // the spec refreshes every 30 s
    SenderConfig config;
    config.send_times = "/dev/shm/nse-mtbt-send-times";
    try {
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            const bool more = i + 1 < argc;
            if (arg == "--feed" && more) {
                feed_path = argv[++i];
            } else if (arg == "--pace" && more) {
                pace = argv[++i];
            } else if (arg == "--max-gap-ms" && more) {
                max_gap_ms = number(argv[++i], arg);
            } else if (arg == "--b-delay-us" && more) {
                config.line_b_delay = static_cast<std::int64_t>(number(argv[++i], arg) * 1e3);
            } else if (arg == "--faults-a" && more) {
                faults_a = argv[++i];
            } else if (arg == "--faults-b" && more) {
                faults_b = argv[++i];
            } else if (arg == "--fault-log" && more) {
                fault_log = argv[++i];
            } else if (arg == "--send-times" && more) {
                config.send_times = argv[++i];
            } else if (arg == "--no-send-times") {
                config.send_times.clear();
            } else if (arg == "--heartbeat-ms" && more) {
                config.heartbeat_idle = static_cast<std::int64_t>(number(argv[++i], arg) * 1e6);
            } else if (arg == "--linger" && more) {
                config.linger_heartbeats = static_cast<int>(number(argv[++i], arg));
            } else if (arg == "--interface" && more) {
                config.addresses.interface = argv[++i];
            } else if (arg == "--recovery-port" && more) {
                recovery_port = static_cast<int>(number(argv[++i], arg));
            } else if (arg == "--serve-ms" && more) {
                serve_ms = number(argv[++i], arg);
            } else if (arg == "--snapshot-interval-ms" && more) {
                snapshot_interval_ms = number(argv[++i], arg);
            } else {
                std::fprintf(stderr,
                             "usage: %s [--feed FILE] [--pace max|rate:N|realtime:SPEED] [--max-gap-ms MS]\n"
                             "          [--b-delay-us US] [--faults-a SPEC] [--faults-b SPEC] [--fault-log FILE]\n"
                             "          [--send-times PATH | --no-send-times] [--heartbeat-ms MS] [--linger N]\n"
                             "          [--interface ADDR] [--recovery-port PORT [--serve-ms MS] [--snapshot-interval-ms MS]]\n"
                             "  fault SPEC: drop=P,burst=PxLEN,dup=P,reorder=PxDEPTH,seed=N\n",
                             argv[0]);
                return 2;
            }
        }
        config.pace = parse_pace(pace, max_gap_ms);
        config.faults_a = parse_faults(faults_a, 1);
        config.faults_b = parse_faults(faults_b, 2);

        const FeedFile feed = FeedFile::load(feed_path);
        std::printf("mtbt_sender: %zu packets on %d streams from %s\n", feed.size(), feed.streams(), feed_path.c_str());
        std::printf("  pace %s, line B delay %lld us\n", pace.c_str(),
                    static_cast<long long>(config.line_b_delay / 1000));
        std::unique_ptr<RecoveryServer> recovery;
        if (recovery_port > 0) {
            const auto interval = static_cast<std::int64_t>(snapshot_interval_ms * 1e6);
            recovery = std::make_unique<RecoveryServer>(feed, config.addresses.interface,
                                                        static_cast<std::uint16_t>(recovery_port), RecoveryLimits{},
                                                        interval);
            recovery->start();
            config.recovery = recovery.get();
            std::printf("  tick recovery on %s:%d", config.addresses.interface.c_str(), recovery_port);
            if (interval > 0) {
                std::printf(", snapshots every %g ms of exchange time", snapshot_interval_ms);
            }
            std::printf("\n");
        }
        std::fflush(stdout);
        const SenderStats stats = run_sender(feed, config);
        print_line("A", stats.line[0]);
        print_line("B", stats.line[1]);
        const double seconds = static_cast<double>(stats.elapsed_ns) / 1e9;
        std::printf("  sent in %.3f s (%.0f packets/s per line)", seconds,
                    seconds > 0 ? static_cast<double>(stats.packets) / seconds : 0.0);
        if (config.pace.mode != PaceMode::Max) {
            std::printf("; latest send %.1f us behind schedule, mean %.2f us",
                        static_cast<double>(stats.max_late_ns) / 1e3,
                        stats.packets > 0
                            ? static_cast<double>(stats.total_late_ns) / 1e3 / static_cast<double>(stats.packets)
                            : 0.0);
        }
        std::printf("\n");
        if (!fault_log.empty()) {
            std::ofstream log(fault_log);
            log << "line,stream,seq,fault\n";
            for (const FaultRecord& f : stats.faults) {
                log << (f.line == Line::A ? 'A' : 'B') << ',' << f.stream << ',' << f.seq << ',' << to_string(f.fault)
                    << '\n';
            }
            std::printf("  %zu faults logged to %s\n", stats.faults.size(), fault_log.c_str());
        }
        if (recovery) {
            // Receivers may still be recovering the last gaps: keep serving for a while.
            std::this_thread::sleep_for(std::chrono::microseconds(static_cast<std::int64_t>(serve_ms * 1e3)));
            recovery->stop();
            const RecoveryServerStats r = recovery->stats();
            std::printf("  recovery: %zu connections (%zu refused, %zu closed for no request), %zu requests, "
                        "%zu served, %zu messages resent\n",
                        r.connections, r.refused_connections, r.deadline_closed, r.requests, r.served, r.messages);
            if (r.snapshots_taken > 0) {
                std::printf("  snapshots: %zu taken, %zu served\n", r.snapshots_taken, r.snapshots_served);
            }
            for (int k = 0; k < static_cast<int>(Refusal::kCount); ++k) {
                if (r.refusals[k] > 0) {
                    std::printf("    refused (%s): %zu\n", to_string(static_cast<Refusal>(k)), r.refusals[k]);
                }
            }
        }
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "mtbt_sender: %s\n", e.what());
        return 1;
    }
}
