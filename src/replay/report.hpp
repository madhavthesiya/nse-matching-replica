#pragma once

// The replication report (plan section 10.5) and the golden files.
//
// Every Mode M difference falls into one of four categories:
//   1. an inferred NSE rule the engine cannot reproduce (named)
//   2. a data boundary (the file is cut inside its final jiffy)
//   3. an engine bug: must be zero (S6)
//   4. unexplained: listed one by one
//
// The F&O sample (Stage-5 plan, 5.5) gets the same treatment in its own "fo" object, and
// its own golden files (fo-*.csv).
//
// The golden files are derived numbers only (prices, counts, hashes), never NSE records.
// They are committed under tests/golden/, so a later change (Stage 3 speed work) can show
// it changed no result.

#include "nse/day.hpp"
#include "replay/auction_replay.hpp"
#include "replay/matching_replay.hpp"
#include "replay/oracle.hpp"

#include <filesystem>
#include <string>

namespace nse::replay {

enum class ReportCategory : std::uint8_t { InferredRule, DataBoundary, EngineBug, Unexplained };
const char* to_string(ReportCategory c);
ReportCategory category_of(MismatchClass c);

struct ReplicationRun {
    const data::Day& day;
    const OracleReport& oracle;     // Mode O
    const AuctionReport& auction;   // Mode A
    const MatchingReport& matching; // Mode M
    const MatchingRules& rules;
};

// The F&O sample (Stage-5 plan, 5.5): no pre-open, so no Mode A.
struct FoReplicationRun {
    const data::Day& day;
    const OracleReport& oracle;     // Mode O
    const MatchingReport& matching; // Mode M
    const MatchingRules& rules;
};

// The whole report as JSON. `machine_json`, if not empty, is embedded as "machine" as is
// (scripts/machine_info.sh writes it). `fo`, if given, adds the F&O sample as its own
// "fo" object; the CM keys don't change.
std::string replication_json(const ReplicationRun& run, const std::string& machine_json,
                             const FoReplicationRun* fo = nullptr);

// Writes auction.csv, book-0915.csv and mode-m.csv into `dir` (created if needed).
void write_golden(const ReplicationRun& run, const std::filesystem::path& dir);

// F&O: writes fo-mode-m.csv (as mode-m.csv) and fo-book-end.csv (every non-empty book at
// the window's end, Mode O) into `dir`. The F&O books start empty, so there is no 09:15 file.
void write_fo_golden(const FoReplicationRun& run, const std::filesystem::path& dir);

} // namespace nse::replay
