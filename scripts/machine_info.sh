#!/usr/bin/env bash
# Prints a JSON object describing the machine, toolchain and code version.
# Every benchmark or replication result file embeds this output (plan section 14).
set -euo pipefail

clean() { tr -d '"' | tr -s '[:space:]' ' ' | sed 's/ *$//'; }
ver()   { command -v "$1" >/dev/null && "$1" --version 2>/dev/null | head -1 | clean || echo "missing"; }

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
sha="$(git -C "$repo_root" rev-parse --short=12 HEAD 2>/dev/null || echo "none")"
dirty="false"
if [[ "$sha" != "none" ]] && [[ -n "$(git -C "$repo_root" status --porcelain --untracked-files=no 2>/dev/null)" ]]; then dirty="true"; fi
wsl="false"; grep -qi microsoft /proc/version && wsl="true"
tsc="$(grep -o -w -E 'constant_tsc|nonstop_tsc' /proc/cpuinfo | sort -u | clean)"
. /etc/os-release

cat <<JSON
{
  "timestamp_utc": "$(date -u +%Y-%m-%dT%H:%M:%SZ)",
  "git_sha": "$sha",
  "git_dirty": $dirty,
  "cpu_model": "$(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2 | sed 's/^ *//' | clean)",
  "logical_cpus": $(nproc),
  "mem_total_kb": $(awk '/MemTotal/ {print $2}' /proc/meminfo),
  "tsc_flags": "$tsc",
  "os": "$(echo "$PRETTY_NAME" | clean)",
  "kernel": "$(uname -r)",
  "wsl": $wsl,
  "gcc": "$(ver g++)",
  "clang": "$(ver clang++)",
  "cmake": "$(ver cmake)"
}
JSON
