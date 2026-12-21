#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-"$root/build/micro-$(date +%Y%m%d-%H%M%S)"}
export PROFILE=micro REPS=${REPS:-3} ORACLE_STRIDE=${ORACLE_STRIDE:-10}
mkdir -p "$out"
mkdir "$out/inputs"
make -C "$root" build/journal_workloads
"$root/build/journal_workloads" "$out/inputs" "${MIB:-12}"
"$root/scripts/run_matrix.sh" "$out" "A=$out/inputs/A.bin" "B=$out/inputs/B.bin" \
    "C=$out/inputs/C.bin" "D=$out/inputs/D.bin"
