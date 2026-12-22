#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
[[ $# -le 1 ]] || { echo "usage: $0 [NEW_OUTPUT_DIR]" >&2; exit 2; }
out=${1:-"$root/build/micro-$(date +%Y%m%d-%H%M%S)"}
export PROFILE=micro REPS=${REPS:-3} ORACLE_STRIDE=${ORACLE_STRIDE:-10} MIB=${MIB:-12}
[[ $MIB =~ ^[1-9][0-9]*$ ]] || { echo "MIB must be a positive integer" >&2; exit 2; }
mkdir -p "$out"
mkdir "$out/inputs"
make -C "$root" build/journal_workloads
"$root/build/journal_workloads" "$out/inputs" "$MIB"
streams=()
for d in A B C D; do streams+=("$d=$out/inputs/$d.bin"); done
"$root/scripts/run_matrix.sh" "$out" "${streams[@]}"
