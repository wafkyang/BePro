#!/usr/bin/env bash
# Usage: REPS=5 ORACLE_STRIDE=100 scripts/run_tc_experiments.sh INPUT_DIR NEW_OUTPUT_DIR
# DATASETS='Scilab CHM=sources.dat VMS=images.bin' selects a subset.
# Use commas for names containing spaces: DATASETS='CHM=tree 1.bin,VMS=vm.raw'.
set -euo pipefail
export LC_ALL=C
root=$(cd "$(dirname "$0")/.." && pwd)
[[ $# == 2 ]] || { echo "usage: $0 INPUT_DIR NEW_OUTPUT_DIR" >&2; exit 2; }
export PROFILE=tc REPS=${REPS:-5} ORACLE_STRIDE=${ORACLE_STRIDE:-100}
pairs=()
datasets=()
if [[ -n ${DATASETS:-} ]]; then
    if [[ $DATASETS == *,* ]]; then
        IFS=, read -r -a specs <<< "$DATASETS"
    else
        read -r -a specs <<< "$DATASETS"
    fi
    [[ $DATASETS != *$'\n'* && $DATASETS != *, && ${#specs[@]} -gt 0 ]] || {
        echo "expected a nonempty single-line DATASETS list" >&2
        exit 2
    }
elif [[ ! -e $1/CHM.bin && ! -e $1/VMS.bin && -f $1/TAR.bin && -f $1/VM.bin ]]; then
    # Older experiments used a different pair of streams. Keep their real names.
    specs=(Scilab LNX TAR VM SOF SYN WEB)
else
    specs=(Scilab LNX CHM WEB VMS SOF SYN)
fi
for spec in "${specs[@]}"; do
    spec=${spec#"${spec%%[![:space:]]*}"}
    spec=${spec%"${spec##*[![:space:]]}"}
    case "$spec" in
        *=*) dataset=${spec%%=*}; input=${spec#*=} ;;
        *.*|*/*) dataset=${spec##*/}; dataset=${dataset%.*}; input=$spec ;;
        *) dataset=$spec; input=$spec.bin ;;
    esac
    if [[ $input != /* ]]; then input=$1/$input; fi
    datasets+=("$dataset")
    pairs+=("$dataset=$input")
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
