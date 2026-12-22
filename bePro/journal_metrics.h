#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <sys/resource.h>
#include "bePro/journal_ada.h"
#include "bePro/journal_control.h"

namespace journal {
constexpr double MiB = 1048576.0;
using Clock = std::chrono::steady_clock;
inline uint64_t since(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
}
enum Stage { Feature, Search, Insert, Dedup, ReadBase, Delta, Self, Chunk, Verify, NumStages };
constexpr const char* stage_names[] = {"feature", "search", "insert", "dedup", "base_read",
                                       "delta", "self", "chunk_io", "verify"};
struct Stats {
    std::array<uint64_t, NumStages> ns{};
    uint64_t total_ns = 0, bytes = 0, unique_bytes = 0, stored = 0, paired_base = 0;
    uint64_t blocks = 0, unique = 0, verified = 0, delta = 0, lz4 = 0, raw = 0;
    uint64_t attempts = 0, self_calls = 0, failed = 0, unpaired = 0, unpaired_raw = 0, observed_gain = 0;
    uint64_t fast_hits = 0, calibrations = 0, paired_attempts = 0;
    uint64_t anchor_refreshes = 0, refresh_cost = 0, anchor_reuses = 0, refresh_blocked = 0;
    uint64_t mature_refreshes = 0, refresh_probes = 0, depth0_inserts = 0;
    uint64_t baseline_buckets = 0, baseline_longest = 0, ada_observations = 0;
    double ada_benefit = 0, ada_insertion = 0, ada_global = 0;
    void snapshot(const AdaControl& ada) {
        ada_benefit = ada.benefit();
        ada_insertion = ada.insertion();
        ada_global = ada.global();
        ada_observations = ada.observations();
    }
    const char* refresh_mode = "off";
    double theta_adapt = 1, r_stream = 0, r_realized = 0, r_eff = 0, r_fresh = 0.15;
    void snapshot(const RefreshController& ctrl) {
        refresh_mode = ctrl.mode();
        theta_adapt = ctrl.theta();
        r_stream = ctrl.stream();
        r_realized = ctrl.realized();
        r_eff = ctrl.effective();
        r_fresh = ctrl.fresh();
        mature_refreshes = ctrl.matureCount();
        refresh_probes = ctrl.probes();
    }
    double lz4_ratio = 1.0;
    uint64_t checks = 0, pruned = 0, depth_sum = 0, max_depth = 0, rejected = 0;
    uint64_t samples = 0, positive = 0, recall = 0, regret = 0, regret_k = 0, oracle_gain = 0;
    uint64_t probes = 0, rss = 0, peak_index = 0, final_budget = 0;
    double p50 = 0, p95 = 0, p99 = 0;
    IndexStats index;
    uint64_t timed() const {
        uint64_t t = 0;
        for (auto x : ns) t += x;
        return t;
    }
    void finish(std::vector<uint64_t>& latencies) {
        if (timed() > total_ns) throw std::logic_error("overlapping stage timers");
        if (!latencies.empty()) {
            const auto percentile = [&](size_t p) {
                const size_t rank = (latencies.size() * p - 1) / 100;
                std::nth_element(latencies.begin(), latencies.begin() + rank, latencies.end());
                return latencies[rank] / 1000.0;
            };
            p50 = percentile(50); p95 = percentile(95); p99 = percentile(99);
        }
        struct rusage usage{};
        if (getrusage(RUSAGE_SELF, &usage) == 0) {
            rss = usage.ru_maxrss;
#ifndef __APPLE__
            rss *= 1024;
#endif
        }
    }
};

// The same fields back human-readable and machine-readable summaries.
inline void report(std::ostream& out, const Config& c, const Stats& s,
                   bool csv, uint64_t independent_base = 0) {
    std::ostringstream keys, values;
    values << std::setprecision(12);
    const auto field = [&](const std::string& name, const auto& v) {
        if (csv) {
            keys << name << ',';
            values << v << ',';
        } else {
            out << std::setprecision(9) << name << '=' << v << '\n';
        }
    };
    field("scheme", c.scheme);
    field("total_bytes", s.bytes); field("unique_bytes", s.unique_bytes);
    field("stored_bytes", s.stored); field("DRR", ratio(s.bytes, s.stored));
    const uint64_t base = s.unpaired ? independent_base : s.paired_base;
    if (base || !s.bytes) {
        field("dedup_lz4_bytes", base);
        field("net_delta_pct", 100 * ratio(double(base) - s.stored, base));
    } else {
        field("dedup_lz4_bytes", "NA"); field("net_delta_pct", "NA");
    }
    field("observed_gain_bytes", s.observed_gain); field("unpaired", s.unpaired);
    field("chunks", s.blocks); field("unique", s.unique); field("verified", s.verified);
    field("delta_blocks", s.delta); field("lz4_blocks", s.lz4); field("raw_blocks", s.raw);
    field("delta_attempts", s.attempts); field("delta_errors", s.failed);
    field("lz4_calls", s.self_calls); field("rejected", s.rejected); field("probes", s.probes);
    field("FSO_pct", 100 * ratio(s.attempts - s.delta, s.attempts));
    field("feature_space_pct", 100 * ratio(s.index.estimated, s.bytes));
    field("search_share_pct", 100 * ratio(s.ns[Search], s.ns[Search] + s.ns[Delta] + s.ns[Self]));
    field("search_MiB_s", ratio(s.unique_bytes * (1e9 / MiB), s.ns[Search]));
    field("retrieval_MiB_s", ratio(s.unique_bytes * (1e9 / MiB), s.ns[Feature]+s.ns[Search]+s.ns[Insert]));
    field("e2e_MiB_s", ratio(s.bytes * (1e9 / MiB), s.total_ns));
    field("p50_us", s.p50); field("p95_us", s.p95); field("p99_us", s.p99);
    field("checks", s.checks); field("pruned", s.pruned); field("final_budget", s.final_budget);
    field("inserted", s.index.inserted); field("skipped", s.index.skipped);
    field("evicted", s.index.evicted); field("cap", s.index.cap);
    field("logical_bytes", s.index.logical); field("estimated_bytes", s.index.estimated);
    field("index_MiB", s.index.estimated / MiB); field("peak_index_MiB", s.peak_index / MiB);
    field("peak_RSS_MiB", s.rss / MiB);
    field("max_depth", s.max_depth); field("avg_depth", ratio(s.depth_sum, s.unique));
    field("samples", s.samples); field("oracle_positive", s.positive); field("top_k", c.top_k);
    if (s.positive) field("top_k_recall_pct", 100 * ratio(s.recall, s.positive));
    else field("top_k_recall_pct", "NA");
    field("oracle_gain_bytes", s.oracle_gain); field("oracle_regret_bytes", s.regret);
    field("top_k_regret_bytes", s.regret_k);
    field("oracle_regret_pct", 100 * ratio(s.regret, s.oracle_gain));
    field("fast_hits", s.fast_hits); field("calibrations", s.calibrations);
    field("paired_attempts", s.paired_attempts); field("lz4_ratio", s.lz4_ratio);
    field("anchor_refreshes", s.anchor_refreshes); field("refresh_cost_bytes", s.refresh_cost);
    field("anchor_reuses", s.anchor_reuses); field("refresh_blocked", s.refresh_blocked);
    field("cal_period", c.cal_period); field("lz4_alpha", c.lz4_alpha);
    field("refresh_mode", s.refresh_mode); field("refresh_beta", c.refresh_beta);
    field("refresh_margin", std::string(s.refresh_mode) == "fixed" ? c.refresh_margin : 0.0);
    field("theta_adapt", s.theta_adapt); field("r_stream", s.r_stream);
    field("r_realized", s.r_realized); field("r_eff", s.r_eff); field("r_fresh", s.r_fresh);
    field("mature_refreshes", s.mature_refreshes); field("refresh_probes", s.refresh_probes);
    field("depth0_inserts", s.depth0_inserts);
    field("total_us", s.total_ns / 1000.0);
    for (int i = 0; i <= NumStages; ++i) {
        const auto time = i == NumStages ? s.total_ns - s.timed() : s.ns[i];
        const std::string label = i == NumStages ? "other" : stage_names[i];
        field(label + "_us", time / 1000.0);
        field(label + "_pct", 100 * ratio(time, s.total_ns));
    }
    field("argus_bins", c.scheme == "argus" ? c.argus_bins : 0);
    field("odess_direction", c.scheme == "odess-first" || c.scheme == "odess-best" ? c.odess_direction : "na");
    field("baseline_buckets", s.baseline_buckets); field("baseline_longest", s.baseline_longest);
    field("ada_benefit", s.ada_benefit); field("ada_insertion", s.ada_insertion);
    field("ada_global", s.ada_global); field("ada_observations", s.ada_observations);
    if (csv) out << keys.str() << "exact_lz4\n" << values.str() << c.exact << '\n';
    else out << "exact_lz4=" << c.exact << '\n';
}

class Trace {
    std::ofstream file_;
    uint64_t number_ = 0, bytes_ = 0, stored_ = 0, evicted_ = 0, unpaired_ = 0, unique_ = 0;
    uint64_t fast_ = 0, calibrations_ = 0, paired_ = 0, anchors_ = 0, cost_ = 0, reuses_ = 0;
    uint64_t probes_ = 0, roots_ = 0, delta_ = 0;
    Signal window_;
public:
    explicit Trace(const Config& c) {
        if (c.trace_csv.empty()) return;
        file_.exceptions(std::ios::failbit | std::ios::badbit);
        file_.open(c.trace_csv);
        file_ << "window,unique,total_bytes,window_bytes,stored_bytes,DRR,cumulative_DRR,"
                 "observed_gain_bytes,unpaired,next_budget,search_share,deep_share,"
                 "logical_bytes,estimated_bytes,evictions,cap,lz4_ratio,fast_hits,calibrations,"
                 "paired_attempts,anchor_refreshes,refresh_cost_bytes,anchor_reuses,"
                 "theta_adapt,r_stream,r_realized,r_eff,r_fresh,mature_refreshes,"
                 "refresh_probes,depth0_inserts,window_delta,"
                 "ada_benefit,ada_insertion,ada_global,ada_observations";
        for (size_t k = 1; k <= c.features; ++k)
            file_ << ",mu" << k << ",p" << k << ",n" << k << ",hits" << k << ",probes" << k;
        file_ << '\n' << std::setprecision(10);
    }
    void add(Signal x) { window_.add(x); }
    void emit(const Config& c, const Stats& s, const Admission& gf, size_t budget) {
        if (!file_.is_open() || bytes_ == s.bytes) return;
        file_ << ++number_ << ',' << s.unique - unique_ << ',' << s.bytes << ','
              << s.bytes - bytes_ << ',' << s.stored - stored_ << ',';
        if (s.stored != stored_) file_ << ratio(s.bytes - bytes_, s.stored - stored_);
        else file_ << "NA";
        file_ << ',' << ratio(s.bytes, s.stored) << ',' << window_.gain << ','
              << s.unpaired - unpaired_ << ',' << budget << ',' << window_.rho() << ','
              << window_.eta() << ',' << s.index.logical << ',' << s.index.estimated << ','
              << s.index.evicted - evicted_ << ',' << s.index.cap << ',' << s.lz4_ratio << ','
              << s.fast_hits - fast_ << ',' << s.calibrations - calibrations_ << ','
              << s.paired_attempts - paired_ << ',' << s.anchor_refreshes - anchors_ << ','
              << s.refresh_cost - cost_ << ',' << s.anchor_reuses - reuses_ << ','
              << s.theta_adapt << ',' << s.r_stream << ',' << s.r_realized << ','
              << s.r_eff << ',' << s.r_fresh << ',' << s.mature_refreshes << ','
              << s.refresh_probes - probes_ << ',' << s.depth0_inserts - roots_ << ','
              << s.delta - delta_ << ',' << s.ada_benefit << ',' << s.ada_insertion
              << ',' << s.ada_global << ',' << s.ada_observations;
        for (size_t k = 1; k <= c.features; ++k) {
            const Band& b = gf.band(k);
            file_ << ',' << b.mu << ',' << b.p << ',' << b.n << ',' << b.hits << ',' << b.probes;
        }
        file_ << '\n';
        bytes_ = s.bytes; stored_ = s.stored; evicted_ = s.index.evicted;
        unpaired_ = s.unpaired; unique_ = s.unique; window_ = {};
        fast_ = s.fast_hits; calibrations_ = s.calibrations; paired_ = s.paired_attempts;
        anchors_ = s.anchor_refreshes; cost_ = s.refresh_cost; reuses_ = s.anchor_reuses;
        probes_ = s.refresh_probes; roots_ = s.depth0_inserts; delta_ = s.delta;
    }
    void close() { if (file_.is_open()) file_.close(); }
};
}  // namespace journal
