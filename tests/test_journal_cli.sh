#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C
dir=$1
bin="$dir/bepro_journal"
input="$dir/journal_fixture.bin"
summary="$dir/cli_summary.csv"
base=0
for scheme in dedup-lz4 finesse-first finesse-best ntrans-first ntrans-best odess-first odess-best \
              palantir-first palantir-best argus ipdps-bepro ada-bepro bepro-j gear-bestfit; do
    "$bin" --scheme "$scheme" "$input" --verify-restore --baseline-bytes "$base" \
        --trace-csv "$dir/$scheme.cli.trace.csv" --sample-stride 10 --csv > "$dir/cli_row.csv"
    if [[ $scheme == dedup-lz4 ]]; then
        awk 'NR==1 {print "dataset,variant,rep," $0}' "$dir/cli_row.csv" > "$summary"
        base=$(awk -F, 'NR==2 {print $4}' "$dir/cli_row.csv")
    fi
    awk -v s="$scheme" 'NR==2 {print "test," s ",1," $0}' "$dir/cli_row.csv" >> "$summary"
done
awk -v reps=1 -v verify=1 -f scripts/validate_runs.awk "$summary"
awk -F, 'NR>1 && ($2!=$4 || seen[$2]++) { exit 1 } END { if (NR!=15) exit 1 }' "$summary"
for config in 'argus --argus-bins 19 --bucket-cap 2' 'odess-best --odess-direction min' \
              'finesse-first --features 15 --sf-count 5 --sf-width 3' \
              'palantir-best --max-chain-depth 0' 'ada-bepro --lower-threshold 0'; do
    read -r -a args <<< "$config"
    "$bin" "$input" --scheme "${args[@]}" --verify-restore --csv > "$dir/cli_variant.csv"
    awk -F, '
        NR==1 {for (i=1;i<=NF;++i) col[$i]=i}
        NR==2 {
            if (!$(col["chunks"]) || $(col["verified"])!=$(col["chunks"])) exit 1
            if ($1=="argus" && ($(col["argus_bins"])!=19 || $(col["cap"])!=2)) exit 1
            if ($1=="odess-best" && $(col["odess_direction"])!="min") exit 1
        }
        END {if (NR!=2) exit 1}
    ' "$dir/cli_variant.csv"
done
for config in 'palantir-first --features 11' 'palantir-best --features 13' \
              'gear-bestfit --threads 0' 'gear-bestfit --threads -1' 'gear-bestfit --threads' \
              'gear-bestfit --oracle-max-candidates -1' 'gear-bestfit --oracle-max-candidates 1.5' \
              'gear-bestfit --oracle-max-candidates' 'bepro-j --threads 2' \
              'bepro-j --oracle-max-candidates 0' 'dedup-lz4 --oracle-max-candidates 4' \
              'finesse-best --features 11' 'finesse-first --sf-count 0' \
              'argus --argus-bins 0' 'argus --argus-bins 1025' 'odess-first --odess-direction bad'; do
    read -r -a args <<< "$config"
    if "$bin" "$input" --scheme "${args[@]}" > /dev/null 2>"$dir/cli_error.txt"; then
        echo "unexpected CLI success for $config" >&2
        exit 1
    fi
    grep -q '^bepro_journal: ' "$dir/cli_error.txt"
done
oracle=(--scheme gear-bestfit --max-chain-depth 0 --top-k 2 --verify-restore --csv)
"$bin" "$input" "${oracle[@]}" --threads 1 > "$dir/oracle-one.csv"
"$bin" --manifest "$dir/experiment-manifest.tsv" "${oracle[@]}" --threads 4 \
    --oracle-max-candidates 0 > "$dir/oracle-four.csv"
"$bin" "$input" "${oracle[@]}" --threads 4 --oracle-max-candidates 4 > "$dir/oracle-cap.csv"
awk -F, '
    FNR==1 {
        for (i=1;i<=NF;++i) col[$i]=i
        n=split("stored_bytes delta_blocks oracle_gain_bytes oracle_regret_bytes top_k_regret_bytes top_k_recall_pct verified delta_attempts", keys, " ")
        next
    }
    {
        ++r
        if (!$(col["chunks"]) || $(col["verified"])!=$(col["chunks"]) || $(col["delta_errors"])) exit 1
        for (i=1;i<=n;++i) {
            if (!(keys[i] in col)) exit 1
            value=$(col[keys[i]])
            if (r==1) ref[keys[i]]=value
            if (r==2 && ("x" value)!=("x" ref[keys[i]])) exit 1
        }
        if (r==3 && ($(col["delta_attempts"])>4*$(col["samples"]) ||
                     $(col["delta_attempts"])>=ref["delta_attempts"])) exit 1
    }
    END {if (r!=3) exit 1}
' "$dir/oracle-one.csv" "$dir/oracle-four.csv" "$dir/oracle-cap.csv"
# Compare all off spellings with the explicit fixed-margin policy.
for mode in disabled zero off enabled legacy; do
    case "$mode" in
        disabled) args=(--no-refresh) ;;
        zero) args=(--refresh-mode fixed --refresh-margin 0) ;;
        off) args=(--refresh-mode off) ;;
        enabled) args=(--refresh-mode fixed --refresh-margin 0.30) ;;
        legacy) args=(--refresh-margin 0.30) ;;
    esac
    "$bin" "$dir/journal_drift.bin" --verify-restore --no-budget-ctrl --cal-period 16 \
        "${args[@]}" --csv > "$dir/refresh-$mode.csv"
done
awk -F, '
    FNR==1 {for (i=1;i<=NF;++i) col[$i]=i; next}
    FNR==2 {
        ++r
        bytes[r]=$(col["stored_bytes"])
        if ($(col["anchor_refreshes"])!=(r>=4) || $(col["max_depth"])!=1) exit 1
        if ($(col["refresh_mode"])!=(r>=4 ? "fixed" : "off")) exit 1
    }
    END {if (r!=5 || bytes[1]!=bytes[2] || bytes[1]!=bytes[3] || bytes[4]>=bytes[1] || bytes[4]!=bytes[5]) exit 1}
' "$dir/refresh-disabled.csv" "$dir/refresh-zero.csv" "$dir/refresh-off.csv" "$dir/refresh-enabled.csv" "$dir/refresh-legacy.csv"
for mode in default amortized off; do
    case "$mode" in
        default) args=(--scheme bepro-j) ;;
        amortized) args=(--refresh-mode amortized --refresh-beta 1.25) ;;
        off) args=(--refresh-mode off) ;;
    esac
    "$bin" "$dir/journal_amortized.bin" --verify-restore --no-budget-ctrl --window 32 \
        --lz4-alpha 1 --cal-period 1000 --trace-csv "$dir/reuse-$mode.trace.csv" \
        "${args[@]}" --csv > "$dir/reuse-$mode.csv"
done
# The first five complete windows leave the final anchor cohort immature.
# Recompute the stream ratio and next threshold from each completed window.
awk -F, '
    function absval(x) { return x < 0 ? -x : x }
    NR==1 {
        for (i=1;i<=NF;++i) col[$i]=i
        n=split("unique window_delta depth0_inserts anchor_refreshes anchor_reuses mature_refreshes refresh_probes r_stream r_realized r_eff r_fresh theta_adapt", names, " ")
        for (i=1;i<=n;++i) if (!(names[i] in col)) exit 1
        next
    }
    {
        roots=$(col["depth0_inserts"])
        stream=$(col["window_delta"])/(roots ? roots : 1)
        realized=$(col["r_realized"])
        mature=$(col["mature_refreshes"])
        eff=(mature>=8 && realized<stream) ? realized : stream
        theta=(1.25+eff*$(col["r_fresh"]))/(1+eff)
        if (theta>1) theta=1
        if ($(col["unique"])!=32 || absval(stream-$(col["r_stream"]))>1e-8 ||
            absval(eff-$(col["r_eff"]))>1e-8 || absval(theta-$(col["theta_adapt"]))>1e-8) exit 1
        refresh+=$(col["anchor_refreshes"])
        reuse+=$(col["anchor_reuses"])
        probes+=$(col["refresh_probes"])
    }
    END {if (NR!=7 || mature!=9 || refresh!=11 || reuse!=165 || probes) exit 1}
' "$dir/reuse-default.trace.csv"
awk -F, '
    FNR==1 {for (i=1;i<=NF;++i) col[$i]=i; next}
    FNR==2 {
        ++r
        stored[r]=$(col["stored_bytes"])
        if ($(col["max_depth"])!=1 || $(col["verified"])!=$(col["chunks"])) exit 1
        if ($(col["refresh_mode"])!=(r<3 ? "amortized" : "off")) exit 1
        if (r<3 && ($(col["anchor_refreshes"])<8 || $(col["mature_refreshes"])<8)) exit 1
        if (r==3 && $(col["anchor_refreshes"])!=0) exit 1
    }
    END {if (r!=3 || stored[1]!=stored[2] || stored[1]>=stored[3]) exit 1}
' "$dir/reuse-default.csv" "$dir/reuse-amortized.csv" "$dir/reuse-off.csv"
for pair in '--scheme unknown' '--feature-extractor bad' '--window 0' '--budget -1' \
            '--budget-min 1024' '--sample-stride 0' '--probe-period 0' '--alpha nan' \
            '--refresh-mode invalid' '--refresh-beta 0.99' '--refresh-beta nan' '--refresh-beta inf' \
            '--cal-period 0' '--lz4-alpha 0' '--lz4-alpha 1.1' '--refresh-margin -0.01' \
            '--refresh-margin 1.01' '--refresh-margin nan' '--lz4-fallback-ratio 1.1' '--baseline-bytes 1'; do
    read -r flag value <<< "$pair"
    if "$bin" "$input" "$flag" "$value" > /dev/null 2>"$dir/cli_error.txt"; then
        echo "unexpected CLI success for $pair" >&2
        exit 1
    fi
    grep -q '^bepro_journal: ' "$dir/cli_error.txt"
done
# Verify CLI --manifest matches single-file output and supports --max-files.
"$bin" --manifest "$dir/experiment-manifest.tsv" --scheme bepro-j --verify-restore --exact-lz4-compare --csv > "$dir/cli_manifest.csv"
"$bin" --input "$input" --scheme bepro-j --verify-restore --exact-lz4-compare --csv > "$dir/cli_single.csv"
awk -F, '
    FNR==1 {for (i=1;i<=NF;++i) col[$i]=i; next}
    FNR==2 {
        ++r
        bytes[r]=$(col["total_bytes"]); stored[r]=$(col["stored_bytes"])
        chunks[r]=$(col["chunks"]); ver[r]=$(col["verified"])
    }
    END {if (r!=2 || bytes[1]!=bytes[2] || stored[1]!=stored[2] || chunks[1]!=chunks[2] || ver[1]!=chunks[1]) exit 1}
' "$dir/cli_manifest.csv" "$dir/cli_single.csv"
"$bin" --manifest "$dir/experiment-manifest.tsv" --max-files 2 --scheme bepro-j --verify-restore --csv > "$dir/cli_manifest_cap.csv"
awk -F, '
    NR==1 {for (i=1;i<=NF;++i) col[$i]=i; next}
    NR==2 {if (!$(col["total_bytes"]) || $(col["verified"])!=$(col["chunks"])) exit 1}
    END {if (NR!=2) exit 1}
' "$dir/cli_manifest_cap.csv"
if "$bin" --input "$input" --max-files 1 > /dev/null 2>"$dir/cli_error.txt"; then
    echo "unexpected CLI success for --max-files without --manifest" >&2
    exit 1
fi
grep -q '^bepro_journal: ' "$dir/cli_error.txt"
echo "Journal CLI passed (14 verified schemes, CSV identities, invalid arguments, multi-file manifest)."
