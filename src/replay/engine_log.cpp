#include "replay/engine_log.hpp"

#include <cstring>
#include <fstream>
#include <stdexcept>
#include <type_traits>

namespace nse::replay {

namespace {

static_assert(std::is_trivially_copyable_v<EngineCommand>, "written to the file as raw bytes");

struct Header {
    char magic[8] = {'N', 'S', 'E', 'E', 'L', 'O', 'G', '1'};
    std::uint32_t command_size = sizeof(EngineCommand);
    std::uint32_t reserved = 0;
    std::uint64_t instruments = 0;
    std::uint64_t commands = 0;
    std::uint64_t expected_trades = 0;
};

template <class T>
void write_array(std::ofstream& out, const std::vector<T>& v) {
    out.write(reinterpret_cast<const char*>(v.data()), static_cast<std::streamsize>(v.size() * sizeof(T)));
}

template <class T>
void read_array(std::ifstream& in, std::vector<T>& v, std::uint64_t n) {
    v.resize(n);
    in.read(reinterpret_cast<char*>(v.data()), static_cast<std::streamsize>(n * sizeof(T)));
}

} // namespace

EngineLog record_engine_log(const data::Day& day, const std::vector<data::BhavRow>& bhavcopy) {
    EngineLog log;
    const MatchingReport m = run_matching(day, bhavcopy, {}, &log.commands);
    log.ticks = engine_tick_sizes(day);
    for (const InstrumentResult& r : m.instruments) {
        log.expected_hashes.push_back(r.our_trades_hash);
        log.expected_trades += r.our_trades;
    }
    return log;
}

void save_engine_log(const EngineLog& log, const std::filesystem::path& path) {
    std::ofstream out(path, std::ios::binary);
    Header h;
    h.instruments = log.ticks.size();
    h.commands = log.commands.size();
    h.expected_trades = log.expected_trades;
    out.write(reinterpret_cast<const char*>(&h), sizeof h);
    write_array(out, log.ticks);
    write_array(out, log.expected_hashes);
    write_array(out, log.commands);
    if (!out) {
        throw std::runtime_error("cannot write " + path.string());
    }
}

EngineLog load_engine_log(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    Header h;
    const Header expected;
    in.read(reinterpret_cast<char*>(&h), sizeof h);
    if (!in || std::memcmp(h.magic, expected.magic, sizeof h.magic) != 0) {
        throw std::runtime_error(path.string() + ": not an engine log");
    }
    if (h.command_size != sizeof(EngineCommand)) {
        throw std::runtime_error(path.string() + ": written by a different build (rebuild it with --save-log)");
    }
    EngineLog log;
    log.expected_trades = h.expected_trades;
    read_array(in, log.ticks, h.instruments);
    read_array(in, log.expected_hashes, h.instruments);
    read_array(in, log.commands, h.commands);
    if (!in || in.peek() != std::char_traits<char>::eof()) {
        throw std::runtime_error(path.string() + ": truncated or too long");
    }
    return log;
}

} // namespace nse::replay
