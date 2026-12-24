#!/usr/bin/env bash
# Shared, local-only driver for ordered binary input streams.
set -euo pipefail
export LC_ALL=C
root=$(cd "$(dirname "$0")/.." && pwd)
[[ $# -ge 2 ]] || { echo "usage: $0 OUTPUT_DIR LABEL=FILE ..." >&2; exit 2; }
export PROFILE=${PROFILE:-standard} REPS=${REPS:-3} ORACLE_STRIDE=${ORACLE_STRIDE:-10}
out=$1
shift
labels=" "
for pair in "$@"; do
    dataset=${pair%%=*}
    [[ $pair == *=* && $dataset =~ ^[a-zA-Z0-9_][a-zA-Z0-9_.-]*$ && $labels != *" $dataset "* ]] || {
        echo "invalid or duplicate dataset label: $dataset" >&2
        exit 2
    }
    labels+="$dataset "
    input=${pair#*=}
    [[ -r $input && -f $input && -s $input ]] || { echo "missing input: $input" >&2; exit 2; }
done
mkdir -p "$out"
mkdir "$out/results"
make -C "$root" bench_suite
{
    uname -a
    "${CXX:-c++}" --version
    git -C "$root" rev-parse HEAD
    git -C "$root" status --short
    echo "PROFILE=$PROFILE REPS=$REPS ORACLE_STRIDE=$ORACLE_STRIDE WINDOW=${WINDOW:-100} VERIFY=${VERIFY:-0} MAX_FILES=${MAX_FILES:-0}"
    echo "DATASETS=${labels:1:${#labels}-2}"
    if [[ $PROFILE == micro ]]; then echo "MIB=${MIB:-12}"; fi
    echo "Source and executable checksums (POSIX cksum)"
    (cd "$root" && cksum Makefile bePro/*.h bePro/*.cpp fastcdc-c/fastcdc_core.c fastcdc-c/fastcdc.h \
        util/lz4.* util/xxhash.h util/gear_ranbd.h util/xdelta3/*.[ch] scripts/* build/bepro_journal)
} > "$out/environment.txt"
first=1
for pair in "$@"; do
    dataset=${pair%%=*}
    input=${pair#*=}
    cksum "$input" >> "$out/inputs.cksum"
    dir="$out/results/$dataset"
    "$root/build/bench_suite" "$input" "$dir" "$dataset"
    awk -v first="$first" 'NR>1 || first' "$dir/summary.csv" >> "$out/summary.csv"
    first=0
done
awk -v profile="$PROFILE" -v reps="$REPS" -v verify="${VERIFY:-0}" -v stride="$ORACLE_STRIDE" \
    -v labels="$labels" -f "$root/scripts/validate_runs.awk" "$out/summary.csv"
awk -f "$root/scripts/summarize_tc.awk" "$out/summary.csv" > "$out/medians.csv"
if [[ $PROFILE == micro || $PROFILE == tc ]]; then
    awk -f "$root/scripts/compare_refresh.awk" "$out/summary.csv" "$out/medians.csv" > "$out/comparison.csv"
fi
awk -v floats=1 -f "$root/scripts/to_latex.awk" "$out/medians.csv" > "$out/tc_main.tex"
echo "Completed $out/medians.csv"
