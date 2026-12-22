# Usage: LC_ALL=C awk -f scripts/summarize_tc.awk summary.csv > medians.csv
# The suite emits comma-free identifiers and numeric values or NA. A missing
# observation propagates through the group, so no partial sample is reported.
BEGIN {
    FS = OFS = ","
    required = split("DRR retrieval_MiB_s e2e_MiB_s p99_us index_MiB peak_RSS_MiB max_depth avg_depth net_delta_pct", names, " ")
    optional = split("peak_index_MiB FSO_pct p50_us p95_us delta_attempts lz4_calls evicted top_k_recall_pct oracle_regret_pct top_k_regret_bytes " \
                     "anchor_refreshes refresh_cost_bytes fast_hits calibrations lz4_ratio cal_period refresh_margin paired_attempts " \
                     "anchor_reuses refresh_blocked lz4_alpha refresh_beta theta_adapt r_stream r_realized r_eff r_fresh " \
                     "mature_refreshes refresh_probes depth0_inserts argus_bins ada_benefit " \
                     "ada_insertion ada_global ada_observations baseline_buckets baseline_longest", extra, " ")
}
function fail(reason) {
    print "summarize_tc.awk: line " NR ": " reason > "/dev/stderr"
    failed = 1
    exit 1
}
{ sub(/\r$/, "") }
NR == 1 {
    if ($1 != "dataset" || $2 != "variant" || $3 != "rep" || $4 != "scheme")
        fail("expected dataset,variant,rep,scheme")
    width = NF
    for (i = 1; i <= NF; ++i) column[$i] = i
    for (i = 1; i <= required; ++i)
        if (!(names[i] in column)) fail("missing column " names[i])
    metrics = required
    for (i = 1; i <= optional; ++i)
        if (extra[i] in column) names[++metrics] = extra[i]
    if ("argus_bins" in column && "checks" in column) names[++metrics] = "checks"
    next
}
{
    if (NF != width || $1 == "" || $2 == "" || $3 == "" || $4 == "")
        fail("malformed row")
    g = $1 SUBSEP $2
    if (seen[g,$3]++) fail("duplicate repetition")
    if (!(g in runs)) {
        groups[++ng] = g
        dataset[g] = $1
        variant[g] = $2
        scheme[g] = $4
    }
    if (scheme[g] != $4) fail("inconsistent scheme for variant")
    if ("odess_direction" in column) {
        direction = $(column["odess_direction"])
        if ((g in directions) && directions[g] != direction) fail("inconsistent Odess direction")
        directions[g] = direction
    }
    if ("refresh_mode" in column) {
        mode = $(column["refresh_mode"])
        if (mode !~ /^(amortized|fixed|off)$/ || ((g in policy) && policy[g] != mode))
            fail("invalid or inconsistent refresh mode")
        policy[g] = mode
    }
    n = ++runs[g]
    for (i = 1; i <= metrics; ++i) {
        x = $(column[names[i]])
        if (x == "NA") missing[g,i] = 1
        if (missing[g,i]) continue
        if (x !~ /^[+-]?([0-9]+([.][0-9]*)?|[.][0-9]+)([eE][+-]?[0-9]+)?$/)
            fail("invalid " names[i] " value")
        # Insertion sort keeps small repetition counts portable to BSD awk.
        x += 0
        for (j = n; j > 1 && v[g,i,j-1] > x; --j) v[g,i,j] = v[g,i,j-1]
        v[g,i,j] = x
    }
}
END {
    if (failed) exit 1
    if (!ng) fail("no measurements")
    printf "dataset,variant,scheme,reps"
    for (i = 1; i <= metrics; ++i)
        printf ",%s_median,%s_min,%s_max", names[i], names[i], names[i]
    if ("refresh_mode" in column) printf ",refresh_mode"
    if ("odess_direction" in column) printf ",odess_direction"
    print ""
    for (f = 1; f <= ng; ++f) {
        g = groups[f]
        n = runs[g]
        printf "%s,%s,%s,%d", dataset[g], variant[g], scheme[g], n
        for (i = 1; i <= metrics; ++i) {
            if (missing[g,i]) {
                printf ",NA,NA,NA"
                continue
            }
            median = (v[g,i,int((n+1)/2)] + v[g,i,int((n+2)/2)]) / 2
            printf ",%.12g,%.12g,%.12g", median, v[g,i,1], v[g,i,n]
        }
        if ("refresh_mode" in column) printf ",%s", policy[g]
        if ("odess_direction" in column) printf ",%s", directions[g]
        print ""
    }
}
