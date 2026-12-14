# Results

Every number quoted in the top-level README must trace back to a file in this folder.

- Dated files, `<kind>-<YYYY-MM-DD>-<git sha>.{json,txt}`, are kept for good: `replication-*.json`
  (`scripts/replicate.sh`), `bench-*.txt` (`scripts/bench_baseline.sh`),
  `bench-compare-<date>-<first sha>..<last sha>.txt` (`scripts/bench_compare.sh`: several
  commits timed against each other in one quiet session) and `cachegrind-*.txt`
  (`scripts/profile_cachegrind.sh`: simulated, so it does not need a quiet machine),
  `stage4-latency-<date>-<sha>.{csv,txt}` (`scripts/latency_run.sh`: the feed's one-way latency,
  every receiver configuration, quiet machine), and `mutation-<date>-<sha>.txt`
  (`scripts/mutation_check.sh` and `scripts/mutation_check_stage4.sh` on a clean worktree of a
  tag: every planted bug must make a test fail; correctness, not timing). A `-smoke-` in the
  name marks a run on the busy laptop that only checked the harness; the file says so in its
  header.
- Undated files hold the latest run, readable: `oracle-mode-o.txt`, `auction-mode-a.txt`,
  `matching-mode-m.txt`, `fo-oracle-mode-o.txt` and `fo-matching-mode-m.txt` (Modes O and M on
  the F&O sample), `python-check.txt` and `python-check-fo.txt` (all from
  `scripts/replicate.sh`), `fo-matching-mode-m-without-multi-leg.txt` (F&O Mode M with the
  multi-leg rule switched off), `stage5-multileg-fuzz.txt` (`apps/diff_fuzz` with 2-leg and
  3-leg orders), `nse-stats.txt`, `nse-stats-fo.txt`,
  `stage1-correctness.txt`, `stage4-encoder-check.txt` (`scripts/encoder_check.sh`: the MTBT
  feed checked from its bytes alone), `stage4-udp-run.txt` (`scripts/feed_run.sh`: the feed
  sent over loopback multicast and checked message by message at the receiver),
  `stage4-loss-sweep.txt` and `.csv` (`scripts/loss_sweep.sh`: loss rates from 0 to 50% per
  line, three seeds each, tick recovery only versus snapshots), `stage4-spsc-smoke.txt` and
  `stage4-spsc-quiet.txt` (`bench/bench_spsc.cpp`: the SPSC ring's memory layouts, threads
  floating and pinned; the smoke run on the busy laptop, the quiet one with heavy apps closed).
- Every file embeds the output of `scripts/machine_info.sh`, the data checksums, the build
  preset, the number of runs, and (for replication) the rule switches used.
- Never edit a result file by hand. If a result is wrong, fix the code and produce a new file.
- Results that show a change did *not* help are kept too.
