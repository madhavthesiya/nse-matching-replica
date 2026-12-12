#pragma once

// Mode M's engine log as a file: every call into the engine's books on the sample's
// regular market, with what replaying it must produce. The speed work (Stage 3) replays
// it without re-running Mode M, under a profiler or cachegrind too.
//
// Binary, this machine's layout (it is a cache, rebuilt by replay_bench --save-log, not an
// exchange format): a header, then the arrays. load_engine_log refuses a file written by
// a build whose EngineCommand differs.

#include "replay/matching_replay.hpp"

#include <cstdint>
#include <filesystem>
#include <vector>

namespace nse::replay {

struct EngineLog {
    std::vector<Price> ticks;                     // per instrument
    std::vector<std::uint64_t> expected_hashes;   // per instrument: Mode M's trade hash
    std::uint64_t expected_trades = 0;
    std::vector<EngineCommand> commands;
};

// Runs Mode M once and records the log.
EngineLog record_engine_log(const data::Day& day, const std::vector<data::BhavRow>& bhavcopy);

void save_engine_log(const EngineLog& log, const std::filesystem::path& path);
EngineLog load_engine_log(const std::filesystem::path& path);

} // namespace nse::replay
