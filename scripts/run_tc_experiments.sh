#!/usr/bin/env bash
# Usage: REPS=5 ORACLE_STRIDE=100 scripts/run_tc_experiments.sh INPUT_DIR NEW_OUTPUT_DIR
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
[[ $# == 2 ]] || { echo "usage: $0 INPUT_DIR NEW_OUTPUT_DIR" >&2; exit 2; }
export PROFILE=tc REPS=${REPS:-5} ORACLE_STRIDE=${ORACLE_STRIDE:-100}
pairs=()
datasets=(Scilab LNX TAR VM SOF SYN WEB)
for dataset in "${datasets[@]}"; do
    pairs+=("$dataset=$1/$dataset.bin")
done
"$root/scripts/run_matrix.sh" "$2" "${pairs[@]}"
# Confirm that each real stream has all three refresh policies in both
# calibrated and exact comparison runs, before consuming the aggregates.
LC_ALL=C awk -F, -v datasets="${datasets[*]}" -v reps="$REPS" '
    BEGIN {
        n = split(datasets, ds, " ")
        expected["bepro-j"] = expected["exact"] = "amortized"
        expected["fixed-refresh"] = expected["exact-fixed"] = "fixed"
        expected["no-refresh"] = expected["exact-no-refresh"] = "off"
    }
    NR == 1 { for (i=1; i<=NF; ++i) if ($i=="refresh_mode") mode=i; next }
    ($2 in expected) && $4 == reps && mode && $mode == expected[$2] { seen[$1,$2]++ }
    END {
        for (i=1; i<=n; ++i)
            for (v in expected)
                if (seen[ds[i],v] != 1) {
                    print "Missing or inconsistent policy: " ds[i] "/" v > "/dev/stderr"
                    exit 1
                }
    }
' "$2/medians.csv"
