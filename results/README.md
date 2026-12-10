# Results

Every number quoted in the top-level README must trace back to a file in this folder.

- Dated files, `<kind>-<YYYY-MM-DD>-<git sha>.{json,txt}`, are kept for good: `replication-*.json`
  (`scripts/replicate.sh`) and `bench-*.txt` (`scripts/bench_baseline.sh`).
- Undated files hold the latest run, readable: `oracle-mode-o.txt`, `auction-mode-a.txt`,
  `matching-mode-m.txt`, `python-check.txt` (all from `scripts/replicate.sh`), `nse-stats.txt`,
  `stage1-correctness.txt`.
- Every file embeds the output of `scripts/machine_info.sh`, the data checksums, the build
  preset, the number of runs, and (for replication) the rule switches used.
- Never edit a result file by hand. If a result is wrong, fix the code and produce a new file.
- Results that show a change did *not* help are kept too.
