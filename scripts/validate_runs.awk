# LC_ALL=C awk -v profile=micro -v reps=3 -v verify=0 -f scripts/validate_runs.awk summary.csv
# Validate the comma-free fields emitted by bench_suite before aggregation.
function fail(message) {
    print "validate_runs.awk: line " NR ": " message > "/dev/stderr"
    failed = 1
    exit 1
}
function number(key,     x) {
    if (!(key in col)) fail("missing column " key)
    x = $(col[key])
    if (x !~ /^[+-]?([0-9]+([.][0-9]*)?|[.][0-9]+)([eE][+-]?[0-9]+)?$/)
        fail("invalid " key)
    return x + 0
}
function count(key,     x) {
    x = number(key)
    if ($(col[key]) !~ /^[0-9]+$/) fail("invalid count " key)
    return x
}
function check_baseline(    method,bins,direction,observed) {
    method = $4
    bins = count("argus_bins")
    direction = $(col["odess_direction"])
    if (method == "argus" && bins != (v == "argus-6" ? 6 : 12))
        fail("incorrect Argus bin count")
    if (method == "argus" && count("baseline_longest") > count("cap"))
        fail("Argus ring exceeds bucket capacity")
    if (method ~ /^odess-/) {
        if (direction != (v ~ /-min$/ ? "min" : "max")) fail("incorrect Odess direction")
    } else if (direction != "na") fail("unexpected Odess direction")
    if (method == "ada-bepro") {
        observed = count("ada_observations")
        if (observed != count("delta_attempts") || number("ada_global") < 0 ||
            number("ada_global") > 1 || number("ada_benefit") < 0 || number("ada_insertion") < 0)
            fail("invalid adaptive baseline observations")
    }
    if (method != "dedup-lz4" && count("inserted") + count("skipped") != unique)
        fail("incomplete insertion accounting")
    if (number("p50_us") < 0 || number("p50_us") > number("p95_us") ||
        number("p95_us") > number("p99_us")) fail("invalid search latency percentiles")
    if (method == "gear-bestfit" && (profile == "micro" || profile == "tc")) {
        if ($3 != 1 || !exact || count("top_k") != 5) fail("invalid oracle run")
        if (stride && count("samples") != int((unique + stride - 1) / stride))
            fail("incorrect oracle sampling stride")
    }
}
function absval(x) { return x < 0 ? -x : x }
# report() prints 12 significant digits, allowing small rounding errors.
function check_ratio(key, expected) {
    if (absval(number(key) - expected) > 1e-10 * (1 + absval(expected)))
        fail("inconsistent " key)
}
function check_policy(refresh,margin,    mode,beta,stream,realized,eff,fresh,mature,probes,roots,expected,theta) {
    mode = $(col["refresh_mode"])
    beta = number("refresh_beta")
    stream = number("r_stream")
    realized = number("r_realized")
    eff = number("r_eff")
    fresh = number("r_fresh")
    mature = count("mature_refreshes")
    probes = count("refresh_probes")
    roots = count("depth0_inserts")
    if (mode !~ /^(amortized|fixed|off)$/ || (mode != "off" && ($4 != "bepro-j" || !limit)))
        fail("invalid effective refresh mode")
    if ((mode == "fixed") != (margin > 0) || (mode == "off" && refresh))
        fail("invalid margin or disabled refresh")
    if (roots > count("inserted") || roots > unique - delta || refresh > roots ||
        mature > refresh || probes > unique || (mode != "amortized" && probes))
        fail("inconsistent anchor history")
    if (stream < 0 || realized < 0 || eff < 0 || (!mature && realized != 0))
        fail("invalid estimated reuse")
    # These are the suite's warm-up and clipping parameters. The minimum
    # guard constrains the current estimate, not the cumulative refresh count.
    expected = (mature >= 8 && realized < stream) ? realized : stream
    check_ratio("r_eff", expected)
    if (mode == "amortized") {
        if (beta < 1 || fresh < 0.02 || fresh > 0.8) fail("invalid amortized parameters")
        theta = (beta + eff * fresh) / (1 + eff)
        check_ratio("theta_adapt", theta < 1 ? theta : 1)
    } else check_ratio("theta_adapt", 1 - margin)
    if ((v == "fixed-refresh" || v == "exact-fixed") && (mode != "fixed" || margin != 0.30))
        fail("incorrect fixed policy")
    if ((v == "no-refresh" || v == "exact-no-refresh") && mode != "off")
        fail("incorrect off policy")
    if ((v == "bepro-j" || v == "exact" || v ~ /^beta-/) && mode != "amortized")
        fail("incorrect amortized policy")
    if ((v == "exact" || v == "exact-fixed" || v == "exact-no-refresh") && !exact)
        fail("missing exact comparison")
    if (v ~ /^beta-[0-9.]+$/) check_ratio("refresh_beta", substr(v, 6) + 0)
}
# Old result archives predate calibration. If any new counter is present,
# require the complete set so an incomplete export cannot pass silently.
function check_refresh(    attempts,paired,hits,cal,period,rate,refresh,cost,margin) {
    attempts = count("delta_attempts")
    paired = count("paired_attempts")
    hits = count("fast_hits")
    cal = count("calibrations")
    period = count("cal_period")
    rate = number("lz4_ratio")
    refresh = count("anchor_refreshes")
    cost = count("refresh_cost_bytes")
    margin = number("refresh_margin")
    if (!period || rate <= 0 || rate > 1 || margin < 0 || margin > 1)
        fail("invalid fast-path or refresh parameter")
    if (hits != unpaired + cal || cal != int(hits / period) || (exact && hits))
        fail("inconsistent fast-path calibration")
    # An oracle target may involve several candidate trials.
    if (cal > paired || paired + unpaired > unique || paired + unpaired > attempts ||
        ($4 != "gear-bestfit" && paired + unpaired != attempts))
        fail("inconsistent paired attempt count")
    if (refresh > paired || refresh + delta > unique || cost < refresh ||
        (!refresh && cost) || cost > stored || (refresh && ((!has_policy && !margin) || !limit || $4 != "bepro-j")))
        fail("inconsistent anchor refresh count or cost")
    if (has_policy) check_policy(refresh, margin)
    if ((v == "no-refresh" || v == "exact-no-refresh") && margin)
        fail("refresh enabled in disabled variant")
    if (v == "exact-no-refresh" && !exact) fail("missing exact comparison")
    if (v ~ /^refresh-[0-9.]+$/) check_ratio("refresh_margin", substr(v, 9) + 0)
    if (v ~ /^cal-[0-9]+$/ && period != substr(v, 5) + 0) fail("wrong calibration period")
}
BEGIN {
    FS = ","
    if (reps != "" && reps !~ /^[1-9][0-9]*$/) fail("invalid reps")
    if (profile != "" && profile !~ /^(standard|micro|tc)$/) fail("unknown benchmark profile")
    nlabels = split(labels, expected_label, " ")
    # The first seven methods are also present in the earlier archives.
    ncore = split("dedup-lz4 ntrans-first ntrans-best odess-first odess-best ipdps-bepro bepro-j " \
                  "finesse-first finesse-best palantir-first palantir-best argus ada-bepro", core, " ")
    for (i = 1; i <= ncore; ++i) main[core[i]] = i
    nexternal = split("argus_bins odess_direction ada_benefit ada_insertion ada_global ada_observations baseline_buckets baseline_longest", external, " ")
    nshared = split("total_bytes unique_bytes chunks unique dedup_lz4_bytes", shared, " ")
    nstages = split("feature search insert dedup base_read delta self chunk_io verify other", stage, " ")
    nnew = split("anchor_refreshes refresh_cost_bytes fast_hits calibrations lz4_ratio cal_period refresh_margin paired_attempts", added, " ")
    npolicy = split("refresh_mode refresh_beta theta_adapt r_stream r_realized r_eff r_fresh mature_refreshes refresh_probes depth0_inserts", policy, " ")
}
{ sub(/\r$/, "") }
NR == 1 {
    if ($1 != "dataset" || $2 != "variant" || $3 != "rep" || $4 != "scheme")
        fail("expected dataset,variant,rep,scheme")
    width = NF
    for (i = 1; i <= width; ++i) {
        if ($i in col) fail("duplicate column " $i)
        col[$i] = i
    }
    for (i = 1; i <= nnew; ++i) if (added[i] in col) has_refresh = 1
    for (i = 1; i <= npolicy; ++i) if (policy[i] in col) ++has_policy
    if (has_policy && (!has_refresh || has_policy != npolicy)) fail("incomplete refresh telemetry")
    for (i = 1; i <= nexternal; ++i) if (external[i] in col) ++has_external
    if ((has_external || profile != "") && (has_external != nexternal || !has_policy))
        fail("incomplete external baseline telemetry")
    next
}
{
    if (NF != width || $1 == "" || $2 == "" || $3 !~ /^[1-9][0-9]*$/ || $4 == "")
        fail("malformed row")
    d = $1
    v = $2
    if (seen[d,v,$3]++) fail("duplicate repetition")
    if (reps && $3 > reps) fail("unexpected repetition")
    if (!($4 in main) && $4 != "gear-bestfit") fail("unknown scheme " $4)
    if (($4 in main) && main[$4] > 7 && !has_external) fail("missing external telemetry")
    method = v
    sub(/-(exact|min)$/, "", method)
    if (v == "ipdps-12" || v == "ipdps-unbounded") method = "ipdps-bepro"
    if (v == "argus-6") method = "argus"
    if (v == "ada-12") method = "ada-bepro"
    if (!(method in main) && method != "gear-bestfit") method = "bepro-j"
    if ($4 != method) fail("wrong scheme for " v)
    if (v != "gear-bestfit") ++runs[d,$3]
    for (i = 1; i <= nshared; ++i) {
        key = shared[i]
        x = count(key)
        if ((d in datasets) && fixed[d,key] != x) fail("inconsistent " key " for " d)
        fixed[d,key] = x
    }
    datasets[d] = 1
    chunks = fixed[d,"chunks"]
    unique = fixed[d,"unique"]
    base = fixed[d,"dedup_lz4_bytes"]
    stored = count("stored_bytes")
    if (unique > chunks || fixed[d,"unique_bytes"] > fixed[d,"total_bytes"] ||
        base > fixed[d,"unique_bytes"] || stored > fixed[d,"unique_bytes"])
        fail("impossible byte or chunk counts")
    delta = count("delta_blocks")
    if (delta + count("lz4_blocks") + count("raw_blocks") != unique)
        fail("encoded block counts do not sum to unique")
    if (count("delta_errors") || count("delta_attempts") < delta)
        fail("invalid delta results")
    if ($4 == "dedup-lz4" && (stored != base || count("delta_attempts")))
        fail("invalid dedup-lz4 reference")
    checked = count("verified")
    if (checked > chunks || (verify && checked != chunks)) fail("incomplete restore verification")
    unpaired = count("unpaired")
    exact = count("exact_lz4")
    if (v ~ /-exact$/ && !exact) fail("missing exact comparison for " v)
    if (has_external) check_baseline()
    if (exact > 1 || (exact && unpaired) || unpaired > delta ||
        count("lz4_calls") + unpaired != unique) fail("inconsistent LZ4 comparisons")
    gain = count("observed_gain_bytes")
    if (!unpaired && base - stored != gain) fail("incorrect paired gain")
    check_ratio("net_delta_pct", base ? 100 * (base - stored) / base : 0)
    check_ratio("DRR", stored ? fixed[d,"total_bytes"] / stored : 0)
    # Match the explicit D_max overrides in bench_suite.sh. Zero is unbounded.
    limit = 1
    if (v ~ /^depth-[0-9]+$/) limit = substr(v, 7) + 0
    if (v == "ipdps-unbounded") limit = 0
    if (v == "im-paired" || v == "im-off-paired") limit = 2
    if (has_refresh) check_refresh()
    depth = count("max_depth")
    avg = number("avg_depth")
    if ((limit && depth > limit) || avg < 0 || avg > depth || (!delta && depth))
        fail("invalid restore depth for " v)
    elapsed = number("total_us")
    sum = 0
    for (i = 1; i <= nstages; ++i) {
        time_us = number(stage[i] "_us")
        if (time_us < 0) fail("negative stage time")
        sum += time_us
    }
    if (elapsed < 0 || absval(sum - elapsed) > 1e-10 * (1 + elapsed))
        fail("stage times do not sum to total_us")
}
END {
    if (failed) exit 1
    if (NR < 2) fail("no measurements")
    if (reps) {
        for (i = 1; i <= nlabels; ++i)
            if (!(expected_label[i] in datasets)) fail("missing stream " expected_label[i])
        for (d in datasets) {
            for (i = 1; i <= (has_external ? ncore : 7); ++i)
                for (rep = 1; rep <= reps; ++rep)
                    if (!seen[d,core[i],rep]) fail("missing " d "/" core[i] "/" rep)
            if (profile == "") continue
            if (profile != "standard" && !seen[d,"gear-bestfit",1]) fail("missing oracle for " d)
            expected_runs = profile == "tc" ? 86 : (profile == "micro" ? 32 : ncore)
            for (rep = 1; rep <= reps; ++rep) {
                if (runs[d,rep] != expected_runs) fail("wrong number of variants for " d "/" rep)
                if (profile != "tc") continue
                for (i = 1; i <= ncore; ++i) {
                    if (core[i] == "dedup-lz4" || core[i] == "bepro-j") continue
                    if (!seen[d,core[i] "-exact",rep]) fail("missing exact " core[i])
                }
                if (!seen[d,"argus-6",rep] || !seen[d,"ada-12",rep] ||
                    !seen[d,"odess-first-min",rep] || !seen[d,"odess-best-min",rep])
                    fail("missing external control")
            }
        }
    }
}
