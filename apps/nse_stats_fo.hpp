#pragma once

#include <filesystem>

// nse_stats --segment fo: facts about NSE's F&O sample (docs/data-format.md, F&O section).
// Returns the process exit code.
int run_fo_stats(const std::filesystem::path& data_dir);
