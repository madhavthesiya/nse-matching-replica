# Results

Every number quoted in the top-level README must trace back to a file in this folder.

- File names: `<kind>-<YYYY-MM-DD>-<git sha>.json`, where `<kind>` is `replication` or `bench`.
- Every file embeds the output of `scripts/machine_info.sh`, the data checksums, the build
  preset, the number of runs, and (for replication) the rule switches used.
- Never edit a result file by hand. If a result is wrong, fix the code and produce a new file.
- Results that show a change did *not* help are kept too.
