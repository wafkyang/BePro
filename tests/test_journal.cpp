#include <cassert>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <thread>
#include "bePro/journal_pipeline.h"
#include "tests/journal_index_tests.h"
#include "tests/journal_baseline_tests.h"

namespace {
using namespace journal;
namespace fs = std::filesystem;

void test_control() {
    Config c;
    Admission gate(c);
    assert(!gate.admit(0));
    for (size_t j = 0; j < c.warm; ++j) {
        assert(gate.admit(1));
        gate.observe(1, 0);
    }
    for (size_t j = 1; j < c.probe_period; ++j) assert(!gate.admit(1));
    assert(gate.admit(1));
    gate.observe(1, 0.6);
    assert(gate.band(1).probes == 1 && gate.band(1).n == c.warm + 1);
    assert(gate.band(1).mu == 0.12 && gate.band(1).p == 0.2);
    assert(gate.admit(1) && gate.admit(2));
    assert(gate.band(2).n == 0);
    gate.unpaired(1);
    assert(gate.band(1).mu == 0.12 && gate.band(1).unpaired == 1);
    c.window = 4; c.budget = 40; c.budget_min = 32; c.budget_max = 50;
    Budget b(c);
    for (int i = 0; i < 4; ++i) b.observe({1, 99, 20, 10});
    assert(b.value() == 50);
    for (int i = 0; i < 4; ++i) b.observe({20, 80, 20, 0});
    assert(b.value() == 50 && b.signal().eta() == 0);
    for (int i = 0; i < 6; ++i) b.observe({90, 10, 0, 0});
    assert(b.value() == 32);
    c.budget_ctrl = false;
    Budget off(c);
    for (int i = 0; i < 10; ++i) off.observe({90, 10, 0, 0});
    assert(off.value() == 40);
}

// A short version chain with edits before the CDC minimum preserves boundaries.
void fixture(const fs::path& path) {
    std::mt19937 rng(123);
    std::ofstream file(path, std::ios::binary);
    std::string chunk(FASTCDC_MAX_SIZE, ' ');
    for (int i = 0; i < 12; ++i) {
        for (char& ch : chunk) ch = static_cast<char>(rng());
        const int n = normalized_chunking_64(reinterpret_cast<const unsigned char*>(chunk.data()),
                                             int(chunk.size()));
        // The byte that triggers normalized CDC starts the *next* chunk.
        if (n < FASTCDC_MAX_SIZE) chunk[0] = chunk[n];
        for (int v = 0; v < 12; ++v) {
            chunk[128 + 16 * v] ^= 7;
            file.write(chunk.data(), n);
            if (v == 0) file.write(chunk.data(), n);
        }
    }
    file << std::string(FASTCDC_MAX_SIZE, 'a') << "tail";
    assert(file.good());
}

Stats check(Config c, const fs::path& path) {
    c.verify = true;
    Pipeline pipeline(c);
    const Stats s = pipeline.run(path.string());
    assert(s.verified == s.blocks && s.bytes == fs::file_size(path));
    assert(s.delta + s.lz4 + s.raw == s.unique);
    assert(s.attempts >= s.delta && !s.failed);
    assert(s.self_calls + s.unpaired == s.unique);
    assert(s.total_ns >= s.timed() && s.p50 <= s.p95 && s.p95 <= s.p99);
    assert(!s.unique || (s.ns[Self] && s.ns[Dedup]));
    if (c.exact) assert(!s.unpaired && s.paired_base == s.stored + s.observed_gain);
    if (c.scheme == "bepro-j") {
        assert(s.fast_hits == s.unpaired + s.calibrations);
        assert(s.calibrations == s.fast_hits / c.cal_period);
        assert(s.paired_attempts + s.unpaired == s.attempts);
        uint64_t observations = 0;
        for (size_t k = 1; k <= c.features; ++k)
            observations += pipeline.admission().band(k).n;
        assert(observations == s.paired_attempts);
    }
    if (!c.max_chain_depth || c.refresh_mode == "off" || c.scheme != "bepro-j" ||
        (c.refresh_mode == "fixed" && !c.refresh_margin))
        assert(!s.anchor_refreshes && !s.refresh_cost && !s.anchor_reuses);
    const auto& records = pipeline.catalog();
    assert(records.size() == s.unique);
    size_t deltas = 0, anchors = 0, refreshes = 0, reuses = 0, mature = 0;
    size_t recent_delta = 0, recent_anchor = 0;
    std::vector<size_t> uses(records.size());
    for (size_t i = 0; i < records.size(); ++i) {
        const auto& r = records[i];
        if (r.inserted_depth0) {
            assert(r.depth == 0 && r.ref == no_id);
            ++anchors;
        }
        if (r.refreshed) {
            assert(r.inserted_depth0);
            ++refreshes;
            mature += records.size() - i > c.window;
        }
        if (records.size() - i <= c.window) {
            recent_delta += r.ref != no_id;
            recent_anchor += r.inserted_depth0;
        }
        if (r.ref == no_id) { assert(!r.depth); continue; }
        ++deltas;
        assert(r.ref < i && r.depth == records[r.ref].depth + 1);
        if (records[r.ref].refreshed) {
            ++reuses;
            if (i - r.ref <= c.window) ++uses[r.ref];
        }
        if (c.max_chain_depth) assert(r.depth <= c.max_chain_depth);
        if (c.max_chain_depth == 1) assert(records[r.ref].depth == 0);
    }
    // Replay discounted counts independently of the controller's ratio update.
    double credit = 0;
    size_t weight = 0;
    for (size_t i = 0; i < records.size(); ++i) {
        assert(records[i].reuse_count == uses[i]);
        const auto ref = records[i].ref;
        if (ref != no_id && records[ref].refreshed && i - ref > c.window) ++credit;
        if (i >= c.window && records[i - c.window].refreshed) {
            if (weight == c.refresh_warm) credit *= double(weight - 1) / weight;
            else ++weight;
            credit += uses[i - c.window];
        }
    }
    assert(deltas == s.delta && anchors == s.depth0_inserts && anchors <= s.index.inserted);
    assert(refreshes == s.anchor_refreshes && reuses == s.anchor_reuses);
    assert(mature == s.mature_refreshes);
    assert(std::abs(s.r_realized - credit / std::max<size_t>(1, weight)) < 1e-10);
    assert(s.r_stream == double(recent_delta) / std::max<size_t>(1, recent_anchor));
    return s;
}

void test_ada_feedback(const fs::path& dir) {
    Config c;
    c.scheme = "ada-bepro";
    c.features = 5;
    c.exact = true;
    c.lower = 0;
    const auto path = dir / "journal_ada.bin";
    std::mt19937 gen(701);
    std::string chunk(FASTCDC_MAX_SIZE, 'Z');
    for (size_t i = 0; i < 6000; ++i) chunk[i] = static_cast<char>(gen());
    { std::ofstream file(path, std::ios::binary); file << chunk; }
    // Even a zero threshold cannot turn a missing candidate into a read
    // from block zero or a bogus feedback observation.
    const auto miss = check(c, path);
    assert(miss.unique == 1 && miss.index.inserted == 1 && !miss.attempts && !miss.ns[ReadBase]);
    assert(!miss.ns[Delta] && miss.self_calls == 1 && !miss.ada_observations && !miss.ada_global);

    // These two fixed-size chunks share exactly two of their five features.
    for (size_t i = 0; i < 4000; ++i) chunk[i] = static_cast<char>(gen());
    { std::ofstream file(path, std::ios::binary | std::ios::app); file << chunk; }
    c.lower = 5;
    const auto rejected = check(c, path);
    assert(rejected.unique == 2 && rejected.rejected == 1 && rejected.self_calls == 2);
    assert(!rejected.attempts && !rejected.ns[ReadBase] && !rejected.ns[Delta]);
    assert(rejected.ada_benefit == 3.5 && rejected.ada_insertion == 4);
    assert(!rejected.ada_observations && !rejected.ada_global);

    c.lower = 2;
    const auto selected = check(c, path);
    assert(selected.attempts == 1 && selected.delta == 1 && selected.ada_observations == 1);
    assert(selected.ada_global > 0 && selected.ada_global < 1);
    c.metadata = 0;
    const auto payload = check(c, path);
    assert(selected.stored == payload.stored + 8 && selected.ada_global == payload.ada_global);
}

// All edits precede the CDC minimum. The constant tail has no cut point,
// giving one record per version, including the final record.
void test_fast_path_and_refresh(const fs::path& dir) {
    constexpr int n = FASTCDC_MAX_SIZE;
    for (bool drift : {false, true}) {
        const auto path = dir / (drift ? "journal_drift.bin" : "journal_weak.bin");
        std::mt19937 rng(drift ? 123 : 7);
        std::string base(n, 'Z'), target = base;
        for (size_t i = 0; i < 6000; ++i) base[i] = static_cast<char>(rng());
        if (drift) {
            target = base;
            for (size_t i = 1500; i < 6000; ++i) target[i] = static_cast<char>(rng());
        } else {
            for (size_t i = 0; i < 6000; ++i)
                target[i] = i % 9 < 2 ? static_cast<char>(rng()) : char('A' + i % 9);
            target.replace(0, 96, base.data(), 96);
        }
        std::vector<char> out(2 * n + 4096);
        const int d = xdelta3_compress_bounded(target.data(), n, base.data(), n,
                                                out.data(), int(out.size()), 1);
        const int l = LZ4_compress_default(target.data(), out.data(), n, int(out.size()));
        assert(d > 0 && d < n / 2 && l > 0 && l < n);
        std::ofstream file(path, std::ios::binary);
        // Train the stream ratio with independent, compressible chunks.
        for (int i = 0; i < 40; ++i) {
            std::string warm(n, 'Z');
            for (size_t j = 0; j < 1100; ++j) warm[j] = static_cast<char>(rng());
            file << warm;
        }
        file << base << target;
        if (drift) {
            for (int i = 0; i < 32; ++i) {
                target[5000] = static_cast<char>(static_cast<unsigned char>(target[5000]) + 1);
                file << target;
            }
        }
        file.close();
        assert(file.good());
        Config c;
        c.refresh_mode = "fixed";
        c.budget_ctrl = false;
        const auto fast = check(c, path);
        c.exact = true;
        const auto exact = check(c, path);
        assert(fast.stored == exact.stored && fast.lz4_ratio < 0.2);
        assert(exact.self_calls == exact.unique && !exact.calibrations);
        if (!drift) {
            // d falls below the old raw-size threshold but loses to actual LZ4.
            assert(d > l && fast.unique == 42 && fast.attempts == 1);
            assert(fast.lz4 == fast.unique && !fast.fast_hits && !fast.anchor_refreshes);
            continue;
        }
        const size_t cost = size_t(d) + c.metadata;
        assert(cost < size_t(l) && cost > (1 - c.refresh_margin) * l);
        assert(fast.unique == 74 && fast.anchor_refreshes == 1 && fast.anchor_reuses == 32);
        assert(fast.refresh_cost == size_t(l) - cost && fast.max_depth == 1);
        assert(fast.fast_hits == 32 && fast.calibrations == 2 && fast.paired_attempts == 3);
        assert(fast.unpaired == 30 && fast.delta == 32);
        // At age W the anchor enters the empirical mean. Subsequent children
        // update only the numerator, leaving its frozen W-block counter intact.
        c.window = 33;
        const auto young = check(c, path);
        assert(!young.mature_refreshes && young.r_realized == 0);
        c.window = 32;
        const auto boundary = check(c, path);
        assert(boundary.mature_refreshes == 1 && boundary.r_realized == 32);
        c.window = 8;
        const auto older = check(c, path);
        assert(older.mature_refreshes == 1 && older.anchor_reuses == 32 && older.r_realized == 32);
        c.window = 100;
        c.exact = false;
        c.cal_period = 1;
        const auto always = check(c, path);
        assert(always.calibrations == 32 && always.self_calls == always.unique);
        assert(always.stored == exact.stored && always.lz4_ratio == exact.lz4_ratio);
        c.cal_period = 16;
        c.refresh_margin = 0;
        const auto stale = check(c, path);
        assert(stale.max_depth == 1 && stale.delta == 33 && stale.bytes == fast.bytes);
        assert(stale.stored > 2 * fast.stored); // same input, more than twice the DRR
        c.max_chain_depth = 0;
        c.refresh_margin = 1;
        assert(check(c, path).max_depth > 1);
        c.max_chain_depth = 2;
        const auto two = check(c, path);
        assert(two.delta && two.max_depth == 1 && two.anchor_refreshes);
    }
}

void test_amortized_control() {
    Config c;
    Config fixed = c;
    fixed.refresh_mode = "fixed";
    fixed.refresh_margin = 0.9;
    RefreshController margin(fixed);
    assert(!margin.opportunity(100, 1000) && !margin.shouldRefresh(100, 1000));
    assert(!margin.shouldRefresh(99, 1000) && margin.shouldRefresh(101, 1000));
    assert(c.refresh_mode == "amortized" && c.refresh_beta == 1.25);
    assert(c.refresh_warm == 8 && c.refresh_period == 32);
    const auto threshold = RefreshController::threshold;
    const auto near = [](double x, double y) { return std::abs(x - y) < 1e-10; };
    for (double fresh : {0.02, 0.15, 0.8}) {
        double last = 1;
        for (size_t reuse = 0; reuse < 100; ++reuse) {
            const double t = threshold(reuse, fresh, c.refresh_beta);
            assert(near(t, std::min(1.0, (1.25 + reuse * fresh) / (1 + reuse))));
            assert(t <= last && t > fresh);
            assert(t >= threshold(reuse, fresh, 1.0));
            assert(t <= threshold(reuse, fresh, 2.0));
            last = t;
        }
    }
    RefreshController settled(c);
    for (size_t n = 1; n <= c.refresh_warm; ++n) {
        settled.settle(n);
        assert(near(settled.realized(), (1 + n) / 2.0));
    }
    settled.settle(0);
    assert(near(settled.realized(), 4.5 * 7 / 8));
    settled.lateReuse();
    assert(settled.matureCount() == 9 && near(settled.realized(), 4.5 * 7 / 8 + 0.125));
    settled.sample(0.35);
    assert(near(settled.fresh(), 0.17));
    settled.sample(0.03);
    assert(near(settled.fresh(), 0.10));
    settled.sample(0.30);
    assert(near(settled.fresh(), 0.12));
    assert(threshold(0.25, 0.5, 1.25) == 1); // conservative plateau
    assert(threshold(0.50, 0.5, 1.25) == 1);
    assert(threshold(0.75, 0.5, 1.25) < 1);
    RefreshController ctrl(c);
    assert(ctrl.stream() == 0 && ctrl.theta() == 1 && near(ctrl.fresh(), 0.15));
    for (size_t i = 0; i < c.window; ++i) {
        assert(!ctrl.shouldRefresh(0.99));
        ctrl.advance(false, true, false, false);
    }
    assert(ctrl.probes() == 0);
    // Replace a complete window of independent anchors with 99 deltas plus one anchor.
    for (size_t i = 1; i < c.window; ++i) ctrl.advance(true, false, false, true);
    assert(ctrl.stream() == c.window - 1 && ctrl.effective() == ctrl.stream());
    assert(!ctrl.shouldRefresh(0) && !ctrl.shouldRefresh(1));
    assert(!ctrl.shouldRefresh(ctrl.theta()));  // strict break-even boundary
    assert(ctrl.shouldRefresh(0.5) && ctrl.fastLimit() < c.fallback_ratio);
    // Damping begins at maturity, not on speculative or missing future references.
    for (size_t i = 1; i < c.refresh_warm; ++i) ctrl.settle(0);
    assert(ctrl.matureCount() == c.refresh_warm - 1 && ctrl.shouldRefresh(0.5));
    ctrl.settle(0);
    assert(ctrl.effective() == 0 && ctrl.realized() == 0 && ctrl.theta() == 1);
    assert(ctrl.fastLimit() < c.fallback_ratio);
    for (size_t i = 1; i < c.refresh_period; ++i) {
        // None of these cases qualifies as a suppressed opportunity.
        assert(!ctrl.shouldRefresh(0.01));
        assert(!ctrl.shouldRefresh(ctrl.fastLimit()));
        assert(!ctrl.shouldRefresh(1));
        assert(!ctrl.shouldRefresh(0.5));
    }
    assert(ctrl.probes() == 0 && ctrl.shouldRefresh(0.5) && ctrl.probes() == 1);
    // A single successful probe contributes 27 uses after eight empty
    // anchors. Its maturity alone changes q=0.5 from suppressed to admitted.
    assert(!ctrl.shouldRefresh(0.5) && ctrl.theta() == 1);
    ctrl.settle(27);
    assert(ctrl.matureCount() == 9 && ctrl.realized() == 3.375 && ctrl.effective() == 3.375);
    const double reopened = threshold(3.375, 0.15, 1.25);
    assert(near(ctrl.theta(), reopened) && ctrl.shouldRefresh(0.5) && ctrl.probes() == 1);
    ctrl.lateReuse();
    assert(ctrl.matureCount() == 9 && near(ctrl.realized(), 3.5));
    assert(ctrl.theta() < reopened);
    // A long unproductive history must not permanently dilute new evidence.
    RefreshController stale(c);
    for (size_t i = 0; i < c.window; ++i) stale.advance(true, false, false, false);
    for (int i = 0; i < 10000; ++i) stale.settle(0);
    for (size_t i = 1; i < c.refresh_period; ++i) assert(!stale.shouldRefresh(0.5));
    assert(stale.shouldRefresh(0.5) && stale.probes() == 1);
    stale.settle(27);
    assert(near(stale.theta(), reopened) && stale.shouldRefresh(0.5) && stale.probes() == 1);
    // Slide again. Long-lived reuse cannot override a low-reuse current workload.
    ctrl.advance(false, true, false, true);
    for (size_t i = 1; i < c.window; ++i) ctrl.advance(false, true, true, false);
    assert(ctrl.stream() == 0 && ctrl.theta() == 1 && !ctrl.shouldRefresh(0.99));
    for (int i = 0; i < 512; ++i) ctrl.sample(0.001);
    assert(near(ctrl.fresh(), 0.02));
    for (int i = 0; i < 512; ++i) ctrl.sample(0.999);
    assert(near(ctrl.fresh(), 0.80));
}

// The first 6 KiB hold the versioned payload. The constant tail preserves
// exactly one FastCDC record per version, so maturity can be checked by ID.
void test_amortized_stream(const fs::path& dir) {
    const auto path = dir / "journal_amortized.bin";
    std::ofstream file(path, std::ios::binary);
    std::mt19937 gen(213);
    std::string block(FASTCDC_MAX_SIZE, 'Z');
    for (size_t i = 0; i < 6000; ++i) block[i] = static_cast<char>(gen());
    constexpr size_t releases = 12, versions = 16;
    for (size_t release = 0; release < releases; ++release) {
        for (size_t i = 3700; i < 5900; ++i) block[i] = static_cast<char>(gen());
        for (size_t version = 0; version < versions; ++version) {
            block[5000] = static_cast<char>(version);
            file << block;
        }
    }
    file.close();
    assert(file.good());
    Config c;
    c.budget_ctrl = false;
    c.window = 32;
    // Disable periodic pairs for this short stream. A new release costs about
    // 36% of LZ4, below lambda but above the high-reuse amortized limit.
    c.cal_period = 1000;
    c.lz4_alpha = 1;
    const auto fast = check(c, path);
    assert(!fast.calibrations && fast.unpaired && fast.paired_attempts >= 8);
    assert(fast.unique == releases * versions && fast.max_depth == 1);
    assert(fast.anchor_refreshes == releases - 1 && fast.depth0_inserts == releases);
    assert(fast.anchor_reuses == (releases - 1) * (versions - 1));
    assert(fast.mature_refreshes == releases - 1 - c.window / versions);
    assert(fast.r_realized == versions - 1 && fast.r_eff == fast.r_realized);
    assert(fast.r_fresh == 0.15 && fast.theta_adapt < c.fallback_ratio);
    c.exact = true;
    const auto paired = check(c, path);
    assert(paired.anchor_refreshes >= 8 && paired.max_depth == 1);
    c.refresh_mode = "fixed";
    const auto fixed = check(c, path);
    c.refresh_mode = "off";
    const auto off = check(c, path);
    assert(fast.stored * 2 < off.stored && paired.stored * 2 < fixed.stored);
}

// Each family has a base, nine near copies and a drifting final version.
// Initially the new anchors see no reuse. Only the probe gets descendants.
void test_probe_recovery(const fs::path& dir) {
    const auto path = dir / "journal_probe.bin";
    std::ofstream file(path, std::ios::binary);
    std::mt19937 gen(213);
    std::string block(FASTCDC_MAX_SIZE, 'Z');
    for (size_t family = 0; family < 8; ++family) {
        for (size_t i = 0; i < 6000; ++i) block[i] = static_cast<char>(gen());
        for (int version = 0; version < 10; ++version) {
            block[5000] = static_cast<char>(version);
            file << block;
        }
        for (size_t i = 3200; i < 5900; ++i) block[i] = static_cast<char>(gen());
        block[5000] = 16;
        file << block;
        if (family == 6) {
            for (int child = 0; child < 16; ++child) {
                block[5000] = static_cast<char>(child);
                file << block;
            }
        }
    }
    file.close();
    assert(file.good());
    Config c;
    c.window = 12;
    c.refresh_warm = 2;
    c.refresh_period = 4;
    c.exact = c.verify = true;
    c.budget_ctrl = c.adaptive_gf = false;
    Pipeline pipeline(c);
    const Stats s = pipeline.run(path.string());
    const auto& v = pipeline.catalog();
    assert(s.unique == 104 && s.verified == 104 && s.max_depth == 1);
    for (size_t i : {10, 21, 32}) assert(v[i].refreshed && !v[i].reuse_count);
    for (size_t i : {43, 54, 65}) assert(!v[i].refreshed && v[i].depth == 1);
    assert(s.refresh_probes == 1 && v[76].refreshed && v[76].reuse_count == 12);
    for (size_t i = 77; i <= 92; ++i) assert(v[i].ref == 76);
    // Twelve uses at maturity plus four later ones, effective weight two.
    assert(s.mature_refreshes == 4 && s.r_realized == 8 && s.anchor_reuses == 16);
    assert(s.anchor_refreshes == 5 && v.back().refreshed && v.back().inserted_depth0);
}

void test_runs(const fs::path& dir) {
    const auto path = dir / "journal_fixture.bin";
    fixture(path);
    Config c;
    c.refresh_mode = "fixed";
    c.exact = true;
    c.window = 11;
    uint64_t base = 0;
    for (auto name : {"dedup-lz4", "finesse-first", "finesse-best", "ntrans-first", "ntrans-best",
                      "odess-first", "odess-best", "palantir-first", "palantir-best", "argus",
                      "ipdps-bepro", "ada-bepro", "gear-bestfit", "bepro-j"}) {
        c.scheme = name;
        c.features = (c.scheme == "ipdps-bepro" || c.scheme == "ada-bepro") ? 5 : 12;
        c.trace_csv = (dir / (c.scheme + "_trace.csv")).string();
        auto s = check(c, path);
        assert(s.blocks > s.unique && s.unique_bytes < s.bytes && s.lz4 && s.raw);
        if (!base) base = s.stored;
        assert(base == s.paired_base);
        if (c.scheme == "dedup-lz4") {
            assert(!s.attempts && !s.ns[ReadBase] && !s.ns[Search] && !s.ns[Feature]);
        } else {
            assert(s.delta && s.ns[Delta] && s.ns[ReadBase] && s.max_depth == 1);
            assert(s.index.inserted + s.index.skipped == s.unique);
        }
        if (c.scheme == "gear-bestfit") {
            assert(s.positive && s.samples == s.unique && s.recall <= s.positive);
            assert(s.regret_k <= s.regret && s.regret <= s.oracle_gain);
        }
        std::ifstream csv(c.trace_csv);
        std::string row;
        assert(std::getline(csv, row) && row.find("mu1,") != std::string::npos);
        const auto commas = std::count(row.begin(), row.end(), ',');
        size_t rows = 0;
        while (std::getline(csv, row)) {
            assert(std::count(row.begin(), row.end(), ',') == commas);
            ++rows;
        }
        assert(rows == (s.unique + c.window - 1) / c.window);
    }
    c.trace_csv.clear();
    c.exact = false;
    const auto fast = check(c, path);
    assert(fast.unpaired && fast.self_calls < fast.unique);
    c.fallback_ratio = 0;
    assert(check(c, path).self_calls == fast.unique);
    c.exact = true;
    for (size_t depth : {2, 4, 0}) {
        c.max_chain_depth = depth;
        auto s = check(c, path);
        assert(depth ? s.max_depth == depth : s.max_depth > 4);
    }
    c.max_chain_depth = 1;
    c.metadata = FASTCDC_MAX_SIZE;
    auto lost = check(c, path);
    assert(lost.attempts && lost.ns[Delta] && !lost.delta && lost.stored == base);
    assert(lost.rejected && lost.probes);
    c.adaptive_gf = false;
    assert(check(c, path).attempts > lost.attempts);
    c = Config{};
    c.scheme = "gear-bestfit"; c.sample_stride = 10;
    auto sparse = check(c, path);
    assert(sparse.samples == (sparse.unique + 9) / 10);
    c.trace_csv = path.string();
    bool blocked = false;
    try { check(c, path); } catch (const std::invalid_argument&) { blocked = true; }
    assert(blocked);
    c = Config{};
    const auto tiny = dir / "journal_tiny.bin";
    { std::ofstream output(tiny); }
    assert(check(c, tiny).blocks == 0);
    { std::ofstream output(tiny); output << 'x'; }
    assert(check(c, tiny).raw == 1);
}

void test_oracle_search() {
    Config c;
    c.scheme = "gear-bestfit";
    std::mt19937 rng(4819);
    for (size_t width : {1, 3, 12, 23}) {
        c.features = width;
        c.prune = true;
        c.oracle_max_candidates = 0;
        BaselineIndex fast(c);
        c.prune = false;
        BaselineIndex full(c);
        c.oracle_max_candidates = 5;
        BaselineIndex capped(c);
        auto draw = [&] {
            Features f(width);
            for (size_t i = 0; i < width; ++i)
                f[i] = rng() % (i % 3 == 0 ? 2 : i % 3 == 1 ? 17 : 1000);
            return f;
        };
        for (Id id = 0; id < 500; ++id) {
            const auto f = draw();
            const size_t depth = rng() % 5 == 0;
            for (auto* index : {&fast, &full, &capped}) index->insert(id, f, depth, 0, 0);
            for (const auto& q : {f, draw()}) {
                const Match ref = full.search(q, false);
                const Match got = fast.search(q, false);
                assert(got.id == ref.id && got.k == ref.k && fast.ranked().empty());
                assert(got.checks + got.pruned == ref.checks);
                if (id % 25 == 0) {
                    full.search(q);
                    capped.search(q);
                    assert(capped.ranked().size() == std::min<size_t>(5, full.ranked().size()));
                    assert(std::equal(capped.ranked().begin(), capped.ranked().end(), full.ranked().begin()));
                }
            }
        }
    }
    // The highest ID matches only the hot bucket. Two older IDs tie at
    // three votes, including the hot bucket skipped by a naive early exit.
    c = Config{};
    c.scheme = "gear-bestfit";
    c.features = 4;
    BaselineIndex hot(c);
    for (Id i = 0; i < 20000; ++i)
        hot.insert(i, {1, i == 10 || i == 20 ? 2u : 0u, i == 10 ? 3u : 0u,
                       i == 20 ? 4u : 0u}, 0, 0, 0);
    const auto m = hot.search({1, 2, 3, 4}, false);
    assert(m.id == 20 && m.k == 3 && m.pruned >= 19990);
}

void test_oracle_pipeline(const fs::path& dir) {
    const auto file = dir / "journal_fixture.bin";
    const auto manifest = dir / "experiment-manifest.tsv";
    Config c;
    c.scheme = "gear-bestfit";
    c.verify = c.exact = true;
    c.max_chain_depth = 0;  // retain all versions, including the delta winners
    c.top_k = 2;
    Pipeline serial(c);
    const Stats ref = serial.run(file.string());
    assert(ref.attempts > 4 * ref.unique && ref.positive && ref.regret && !ref.failed);
    auto compare = [&](const Config& cfg, const Pipeline& expected, const Stats& a) {
        Pipeline run(cfg);
        const Stats b = run.run((cfg.manifest ? manifest : file).string());
        assert(b.timed() <= b.total_ns && b.verified == b.blocks && b.verified == a.verified);
        assert(b.attempts == a.attempts && b.failed == a.failed && b.stored == a.stored);
        assert(b.delta == a.delta && b.samples == a.samples && b.positive == a.positive);
        assert(b.oracle_gain == a.oracle_gain && b.regret == a.regret);
        assert(b.regret_k == a.regret_k && b.recall == a.recall);
        assert(run.catalog().size() == expected.catalog().size());
        for (size_t i = 0; i < run.catalog().size(); ++i) {
            assert(run.catalog()[i].ref == expected.catalog()[i].ref);
            assert(run.catalog()[i].depth == expected.catalog()[i].depth);
        }
    };
    c.threads = 4;
    compare(c, serial, ref);
    c.manifest = true;
    compare(c, serial, ref);
    c.threads = 1;
    compare(c, serial, ref);
    c.manifest = false;
    c.oracle_max_candidates = 4;
    Pipeline limited(c);
    const Stats cap = limited.run(file.string());
    assert(cap.attempts <= 4 * cap.samples && cap.attempts < ref.attempts);
    assert(cap.attempts > 3 * cap.samples && cap.verified == cap.blocks && !cap.failed);
    c.threads = 4;
    compare(c, limited, cap);
    c.oracle_max_candidates = 0;
    c.threads = 1;
    c.sample_stride = 3;
    c.prune = false;
    Pipeline exhaustive(c);
    const Stats sparse = exhaustive.run(file.string());
    c.prune = true;
    c.threads = 4;
    c.manifest = true;
    compare(c, exhaustive, sparse);

    // Force repeated LRU evictions during concurrent, cross-segment reads.
    std::ifstream in(file, std::ios::binary);
    const std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    InputStream stream;
    stream.open(manifest.string(), true, 0, "");
    assert(stream.segmentCount() > 128);
    std::vector<std::thread> readers;
    for (size_t i = 0; i < 4; ++i) readers.emplace_back([&, i] {
        std::mt19937 gen(107 + i);
        std::vector<char> buf(32768);
        for (size_t j = 0; j < 400; ++j) {
            const size_t offset = gen() % (raw.size() - buf.size() + 1);
            stream.pread(offset, buf.data(), buf.size());
            assert(!std::memcmp(buf.data(), raw.data() + offset, buf.size()));
        }
    });
    for (auto& reader : readers) reader.join();
}

void test_manifest_input(const fs::path& dir) {
    const auto full = dir / "journal_fixture.bin";
    std::ifstream in(full, std::ios::binary);
    std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    assert(raw.size() > 200000);

    // Split across >128 segments (including mid-chunk splits and an empty segment)
    // to verify cross-boundary chunking, cross-boundary pread, and FD-cache eviction.
    const auto seg_dir = dir / "manifest_segs";
    fs::create_directories(seg_dir);
    const auto tsv = dir / "experiment-manifest.tsv";
    const auto lst = dir / "parts.list";
    std::ofstream tsv_out(tsv), lst_out(lst);
    tsv_out << "version\tpath\tbytes\tsha256\n";
    lst_out << "# plain manifest with comments\n\n";

    size_t pos = 0, idx = 0;
    const size_t step = std::max<size_t>(1, raw.size() / 135);
    while (pos < raw.size()) {
        if (idx == 3) {
            const auto empty_seg = seg_dir / "seg_empty.tar";
            { std::ofstream z(empty_seg, std::ios::binary); }
            tsv_out << "000\tmanifest_segs/seg_empty.tar\t0\tdeadbeef\n";
            lst_out << fs::absolute(empty_seg).string() << "\n";
        }
        const size_t n = std::min(step + (idx % 7) * 113, raw.size() - pos);
        const std::string name = "seg_" + std::to_string(idx) + ".tar";
        const auto seg_path = seg_dir / name;
        {
            std::ofstream out(seg_path, std::ios::binary);
            out.write(raw.data() + pos, static_cast<std::streamsize>(n));
            assert(out.good());
        }
        tsv_out << (idx + 1) << "\tmanifest_segs/" << name << "\t" << n << "\t00\n";
        lst_out << "manifest_segs/" << name << "\n";
        pos += n;
        ++idx;
    }
    tsv_out.close();
    lst_out.close();
    assert(idx > 130);

    Config single;
    single.scheme = "bepro-j";
    single.exact = true;
    single.verify = true;
    single.window = 11;
    Pipeline p_single(single);
    const Stats s_single = p_single.run(full.string());

    for (const auto& mpath : {tsv, lst}) {
        Config mc = single;
        mc.manifest = true;
        Pipeline p_m(mc);
        const Stats s_m = p_m.run(mpath.string());
        assert(s_m.bytes == s_single.bytes);
        assert(s_m.blocks == s_single.blocks);
        assert(s_m.unique == s_single.unique);
        assert(s_m.unique_bytes == s_single.unique_bytes);
        assert(s_m.stored == s_single.stored);
        assert(s_m.delta == s_single.delta);
        assert(s_m.lz4 == s_single.lz4);
        assert(s_m.raw == s_single.raw);
        assert(s_m.attempts == s_single.attempts);
        assert(s_m.verified == s_single.blocks);
        assert(s_m.anchor_refreshes == s_single.anchor_refreshes);
    }

    // max_files cap stops cleanly after the first 2 segments.
    Config capped = single;
    capped.manifest = true;
    capped.max_files = 2;
    Pipeline p_cap(capped);
    const Stats s_cap = p_cap.run(tsv.string());
    const uint64_t two_size = fs::file_size(seg_dir / "seg_0.tar") + fs::file_size(seg_dir / "seg_1.tar");
    assert(s_cap.bytes == two_size && s_cap.verified == s_cap.blocks);

    // Byte size mismatch in TSV is rejected.
    const auto bad_tsv = dir / "bad-manifest.tsv";
    {
        std::ofstream out(bad_tsv);
        out << "version\tpath\tbytes\n001\tmanifest_segs/seg_0.tar\t1\n";
    }
    bool failed = false;
    try {
        Config bc = single;
        bc.manifest = true;
        Pipeline p_bad(bc);
        (void)p_bad.run(bad_tsv.string());
    } catch (const std::runtime_error&) { failed = true; }
    assert(failed);

    // Trace aliasing either manifest or segment is rejected.
    failed = false;
    try {
        Config tc = single;
        tc.manifest = true;
        tc.trace_csv = (seg_dir / "seg_0.tar").string();
        Pipeline p_tr(tc);
        (void)p_tr.run(tsv.string());
    } catch (const std::invalid_argument&) { failed = true; }
    assert(failed);
}
}  // namespace

int main(int argc, char** argv) {
    assert(argc == 2);
    fastCDC_init();
    test_journal_index();
    test_journal_baselines();
    test_control();
    test_runs(argv[1]);
    test_ada_feedback(argv[1]);
    test_fast_path_and_refresh(argv[1]);
    test_amortized_control();
    test_amortized_stream(argv[1]);
    test_probe_recovery(argv[1]);
    test_manifest_input(argv[1]);
    test_oracle_search();
    test_oracle_pipeline(argv[1]);
    std::cout << "Journal tests passed (14 schemes, 19200 index and 4000 oracle differential searches, parallel restore, depth, calibration, fixed and amortized refresh, control, telemetry, multi-file manifest).\n";
}
