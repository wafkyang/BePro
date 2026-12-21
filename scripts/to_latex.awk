# Core rows only. All metrics and ablations remain in medians.csv.
BEGIN {
    FS=","
    print "% Generated from medians.csv. Throughput in MiB/s, P99 in microseconds."
    print "\\begin{tabular}{llrrrrrr}"
    print "\\hline"
    print "Stream & Method & DRR & Retrieval & End-to-end & P99 & Index (MiB) & Depth \\\\"
    print "\\hline"
}
NR==1 { for(i=1;i<=NF;++i) col[$i]=i; next }
$2==$3 && $2!="gear-bestfit" {
    if (prev && prev!=$1) print "\\hline"
    prev=$1
    retrieval=sprintf("%.1f",$(col["retrieval_MiB_s_median"]))
    tail=sprintf("%.3f",$(col["p99_us_median"]))
    if ($2=="dedup-lz4") retrieval=tail="--"
    printf "%s & %s & %.4f & %s & %.1f & %s & %.3f & %d \\\\\n", $1,$2,$(col["DRR_median"]),retrieval,$(col["e2e_MiB_s_median"]),tail,$(col["index_MiB_median"]),$(col["max_depth_median"])
}
END {
    print "\\hline"
    print "\\end{tabular}"
}
