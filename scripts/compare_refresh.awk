# LC_ALL=C awk -f scripts/compare_refresh.awk summary.csv medians.csv
# Subtract within a repetition before taking the median. A timing-dependent
# budget can change the selected references between runs.
BEGIN {
    FS = OFS = ","
    variants = split("ipdps-bepro no-refresh fixed-refresh bepro-j", variant, " ")
    for (i = 1; i <= variants; ++i) wanted[variant[i]] = 1
    header = "DRR,net_delta_pct,e2e_MiB_s,p99_us,index_MiB,anchor_refreshes,anchor_reuses,refresh_cost_bytes,max_depth,avg_depth"
    fields = split(header, metric, ",")
}
function fail(message) {
    print "compare_refresh.awk: " message > "/dev/stderr"
    failed = 1
    exit 1
}
FNR == 1 {
    if ($1 != "dataset" || $2 != "variant") fail("invalid input header")
    if (NR == 1) {
        for (i = 1; i <= NF; ++i) if ($i == "stored_bytes") bytes = i
        if (!bytes || $3 != "rep") fail("expected summary.csv first")
    } else {
        if ($4 != "reps") fail("expected medians.csv second")
        for (i = 1; i <= NF; ++i) col[$i] = i
        for (i = 1; i <= fields; ++i)
            if (!((metric[i] "_median") in col)) fail("missing " metric[i])
    }
    next
}
!($2 in wanted) { next }
NR == FNR {
    if (seen[$1,$2,$3]++) fail("duplicate run")
    stored[$1,$2,$3] = $bytes
    next
}
{
    if (!dataset[$1]++) order[++count] = $1
    if (reps[$1,$2]++) fail("duplicate aggregate")
    reps[$1,$2] = $4
    for (i = 1; i <= fields; ++i) values[$1,$2] = values[$1,$2] OFS $(col[metric[i] "_median"])
}
END {
    if (failed) exit 1
    if (!count) fail("no matched datasets")
    print "dataset,variant," header ",saved_vs_no_refresh_bytes"
    for (i = 1; i <= count; ++i) {
        d = order[i]
        n = reps[d,"no-refresh"]
        for (j = 1; j <= variants; ++j) {
            v = variant[j]
            if (!n || reps[d,v] != n) fail("missing or unmatched repetitions for " d "/" v)
            for (r = 1; r <= n; ++r) {
                if (!seen[d,"no-refresh",r] || !seen[d,v,r]) fail("missing run")
                x = stored[d,"no-refresh",r] - stored[d,v,r]
                for (k = r; k > 1 && diff[k-1] > x; --k) diff[k] = diff[k-1]
                diff[k] = x
            }
            saved = (diff[int((n+1)/2)] + diff[int((n+2)/2)]) / 2
            print d, v values[d,v], sprintf("%.16g", saved)
        }
    }
}
