# The matrix driver emits standalone floats with at most two streams each.
# Per-stream outputs retain a bare tabular for custom wrappers.
function begin_table() {
    if (floats) {
        print "\\begin{table*}[t]"
        print "\\centering\\scriptsize"
        print "\\caption{Median data reduction, retrieval and end-to-end throughput (MiB/s), search P99 ($\\mu$s), index size (MiB), and maximum restore depth.}"
        printf "\\label{tab:tc-main-%d}\n", ++part
    }
    print "\\begin{tabular}{llrrrrrr}"
    print "\\hline"
    print "Stream & Method & DRR & Retrieval & End-to-end & P99 & Index (MiB) & Depth \\\\"
    print "\\hline"
}
function end_table() {
    print "\\hline"
    print "\\end{tabular}"
    if (floats) print "\\end{table*}"
}
BEGIN {
    FS=","
    print "% Generated from medians.csv. Throughput in MiB/s, P99 in microseconds."
}
NR==1 { for(i=1;i<=NF;++i) col[$i]=i; next }
$2==$3 && $2!="gear-bestfit" {
    if (!streams || prev!=$1) {
        if (floats && streams && streams%2==0) end_table()
        if (!streams || (floats && streams%2==0)) begin_table()
        else print "\\hline"
        prev=$1
        # Avoid implementation-specific backslash handling in awk replacement strings.
        n=split($1,parts,"_")
        stream=parts[1]
        for (i=2;i<=n;++i) stream=stream "\\_" parts[i]
        ++streams
    }
    retrieval=sprintf("%.1f",$(col["retrieval_MiB_s_median"]))
    tail=sprintf("%.3f",$(col["p99_us_median"]))
    if ($2=="dedup-lz4") retrieval=tail="--"
    printf "%s & %s & %.4f & %s & %.1f & %s & %.3f & %d \\\\\n", stream,$2,$(col["DRR_median"]),retrieval,$(col["e2e_MiB_s_median"]),tail,$(col["index_MiB_median"]),$(col["max_depth_median"])
}
END {
    if (!streams) exit 1
    end_table()
}
