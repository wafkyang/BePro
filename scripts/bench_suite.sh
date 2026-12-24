#!/usr/bin/env bash
# One process per cell: process high-water RSS cannot leak between schemes.
set -euo pipefail
export LC_ALL=C
if [[ $# -lt 2 || $# -gt 3 ]]; then
    echo "usage: build/bench_suite INPUT OUTPUT_DIR [LABEL]" >&2
    exit 2
fi
root=$(cd "$(dirname "$0")/.." && pwd)
input=$1 out=$2 dataset=${3:-data}
reps=${REPS:-3} profile=${PROFILE:-standard} stride=${ORACLE_STRIDE:-10}
oracle_cap=${ORACLE_MAX_CANDIDATES:-0}
[[ ${ORACLE_THREADS:-1} =~ ^[1-9][0-9]*$ && $oracle_cap =~ ^[0-9]+$ ]] || {
    echo "expected ORACLE_THREADS >= 1 and ORACLE_MAX_CANDIDATES >= 0" >&2
    exit 2
}
[[ -f $input && -r $input && -s $input && $dataset =~ ^[a-zA-Z0-9_][a-zA-Z0-9_.-]*$ ]] || {
    echo "expected readable nonempty file and simple dataset label" >&2
    exit 2
}
[[ $reps =~ ^[1-9][0-9]*$ && $stride =~ ^[1-9][0-9]*$ && ${VERIFY:-0} =~ ^[01]$ ]] || {
    echo "REPS and ORACLE_STRIDE must be positive integers, VERIFY must be 0 or 1" >&2
    exit 2
}
case "$profile" in standard|micro|tc) ;; *) echo "unknown PROFILE" >&2; exit 2 ;; esac
mkdir -p "$out"
mkdir "$out/runs"  # refuse accidental reuse of an experiment
bin="$root/build/bepro_journal"
base=0
input_flag=--input
base_name=$(basename "$input")
if [[ $input == *.manifest || $input == *.list || $base_name == *manifest*.tsv ]]; then
    input_flag=--manifest
fi
run_case() {
    local variant=$1 scheme=$2 file trace
    shift 2
    file="$out/runs/$variant.$rep.csv"
    trace="$out/runs/$variant.$rep.trace.csv"
    local args=("$input_flag" "$input" --scheme "$scheme" --csv --window "${WINDOW:-100}" --trace-csv "$trace")
    if [[ $input_flag == --manifest && -n ${MAX_FILES:-} ]]; then args+=(--max-files "$MAX_FILES"); fi
    if [[ $base != 0 ]]; then args+=(--baseline-bytes "$base"); fi
    if [[ ${VERIFY:-0} == 1 ]]; then args+=(--verify-restore); fi
    printf '%q ' "$bin" "${args[@]}" "$@" >> "$out/commands.sh"
    printf '\n' >> "$out/commands.sh"
    "$bin" "${args[@]}" "$@" > "$file"
    if [[ $variant == dedup-lz4 ]]; then
        base=$(awk -F, 'NR==1 {for(i=1;i<=NF;i++) if($i=="stored_bytes") k=i}
                        NR==2 && k {print $k}' "$file")
        [[ $base =~ ^[1-9][0-9]*$ ]] || exit 1
    fi
    awk -v d="$dataset" -v v="$variant" -v r="$rep" -v first="$first" '
        NR==1 && first {print "dataset,variant,rep," $0}
        NR==2 {print d "," v "," r "," $0}
        END {if(NR!=2) exit 1}' "$file" >> "$out/summary.csv"
    first=0
}
first=1
schemes=(finesse-first finesse-best ntrans-first ntrans-best odess-first odess-best
         palantir-first palantir-best argus ipdps-bepro ada-bepro bepro-j)
for ((rep=1;rep<=reps;rep++)); do
    echo "$dataset  $rep/$reps  $profile" >&2
    base=0
    run_case dedup-lz4 dedup-lz4
    # Alternate traversal to reduce systematic run-order bias.
    for ((i=0;i<${#schemes[@]};i++)); do
        pos=$i
        if ((rep%2==0)); then pos=$((${#schemes[@]}-1-i)); fi
        run_case "${schemes[pos]}" "${schemes[pos]}"
    done
    [[ $profile != standard ]] || continue
    run_case fixed-refresh bepro-j --refresh-mode fixed --refresh-margin 0.30
    run_case no-refresh bepro-j --refresh-mode off
    run_case exact bepro-j --exact-lz4-compare
    run_case exact-fixed bepro-j --exact-lz4-compare --refresh-mode fixed --refresh-margin 0.30
    run_case exact-no-refresh bepro-j --exact-lz4-compare --refresh-mode off
    run_case fallback-25 bepro-j --lz4-fallback-ratio 0.25
    run_case ipdps-12 ipdps-bepro --features 12
    run_case no-gf bepro-j --no-adaptive-gf
    run_case no-rare bepro-j --no-rare-first
    run_case no-budget bepro-j --no-budget-ctrl
    run_case no-prune bepro-j --no-prune --no-budget-ctrl
    run_case no-im bepro-j --no-im
    run_case depth-0 bepro-j --max-chain-depth 0
    run_case depth-2 bepro-j --max-chain-depth 2
    run_case depth-4 bepro-j --max-chain-depth 4
    run_case im-paired bepro-j --max-chain-depth 2 --bucket-cap 2 --exact-lz4-compare
    run_case im-off-paired bepro-j --max-chain-depth 2 --bucket-cap 2 --exact-lz4-compare --no-im
    run_case budget-64 bepro-j --budget 64 --no-budget-ctrl
    run_case rabin bepro-j --feature-extractor rabin
    if ((rep==1)); then
        oracle_args=(--exact-lz4-compare --sample-stride "$stride" --top-k 5 --threads "${ORACLE_THREADS:-1}")
        if [[ $oracle_cap =~ [1-9] ]]; then oracle_args+=(--oracle-max-candidates "$oracle_cap"); fi
        run_case gear-bestfit gear-bestfit "${oracle_args[@]}"
    fi
    [[ $profile == tc ]] || continue
    run_case argus-6 argus --argus-bins 6
    run_case ada-12 ada-bepro --features 12
    for method in odess-first odess-best; do
        run_case "$method-min" "$method" --odess-direction min
    done
    # Keep the fixed-margin and amortized policy sweeps separate.
    for margin in 0.10 0.20 0.40 0.50 1.00; do
        run_case "refresh-$margin" bepro-j --refresh-mode fixed --refresh-margin "$margin"
    done
    for beta in 1 1.1 1.5 2; do
        run_case "beta-$beta" bepro-j --refresh-mode amortized --refresh-beta "$beta"
    done
    for period in 1 4 8 32 64; do
        run_case "cal-$period" bepro-j --cal-period "$period"
    done
    for method in "${schemes[@]}"; do
        [[ $method != bepro-j ]] || continue  # Already included as "exact".
        run_case "$method-exact" "$method" --exact-lz4-compare
    done
    for b in 128 256 1024 2048 4096 8192; do
        run_case "budget-$b" bepro-j --budget "$b" --no-budget-ctrl
    done
    for cap in 128 512 1024 8192; do run_case "cap-$cap" bepro-j --bucket-cap "$cap"; done
    for mb in 16 64 256 1024; do run_case "memory-$mb" bepro-j --memory-budget-mb "$mb"; done
    for period in 8 32 128; do
        run_case "probe-$period" bepro-j --probe-period "$period" --exact-lz4-compare
    done
    for tau in 0.01 0.05 0.1; do run_case "tau-$tau" bepro-j --tau-gain "$tau" --exact-lz4-compare; done
    run_case ipdps-unbounded ipdps-bepro --max-chain-depth 0 --exact-lz4-compare
    run_case no-gf-exact bepro-j --no-adaptive-gf --exact-lz4-compare
    run_case no-rare-fixed bepro-j --no-rare-first --no-budget-ctrl
    run_case no-budget-exact bepro-j --no-budget-ctrl --exact-lz4-compare
    run_case fallback-75 bepro-j --lz4-fallback-ratio 0.75
done
awk -v profile="$profile" -v reps="$reps" -v verify="${VERIFY:-0}" -v stride="$stride" \
    -f "$root/scripts/validate_runs.awk" "$out/summary.csv"
awk -f "$root/scripts/summarize_tc.awk" "$out/summary.csv" > "$out/medians.csv"
awk -f "$root/scripts/to_latex.awk" "$out/medians.csv" > "$out/tc_main.tex"
