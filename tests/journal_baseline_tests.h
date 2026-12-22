#pragma once

#include <algorithm>
#include <cassert>
#include <cmath>
#include <optional>
#include <random>

#include "bePro/baselines.h"
#include "bePro/journal_ada.h"
#include "bePro/bepro_index.h"
#include "bePro/best_fit.h"

namespace baseline_tests {
using namespace journal;

inline void finesse(const std::vector<unsigned char>& bytes) {
    for (const auto* name : {"finesse-first", "finesse-best"}) {
        Config c;
        c.scheme = name;
        FeatureExtractor extractor(c);
        assert(extractor.extract(nullptr, 0).empty());
        for (size_t n : {1, 11, 12, 13, 31, 32, 33, 383, 384, 385, 8192}) {
            const std::vector<unsigned char> exact(bytes.begin(), bytes.begin() + n);
            const auto f = extractor.extract(exact.data(), n);
            if (n < c.features) {
                assert(f.empty());
                continue;
            }
            assert(f.size() == c.features);
            // Independently rehash every complete window. Crossing into the
            // next subchunk must not affect the maximum, even in-bounds.
            for (size_t i = 0; i < c.features; ++i) {
                const size_t begin = n * i / c.features, end = n * (i + 1) / c.features;
                const size_t w = std::min(c.window_size, end - begin);
                uint64_t peak = 0;
                for (size_t j = begin; j + w <= end; ++j) {
                    uint64_t fp = 0;
                    for (size_t k = j; k < j + w; ++k) fp = (37 * fp + exact[k]) % 1000000007;
                    peak = std::max(peak, fp);
                }
                assert(f[i] == peak);
            }
        }
        BaselineIndex idx(c);
        const Features query{10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110, 120};
        // Permutations within each group must produce identical sorted SFs.
        idx.insert(0, {20, 30, 10, 60, 40, 50, 90, 80, 70, 120, 110, 100}, 0, 0, 0);
        auto hit = idx.search(query);
        const bool first = c.scheme == "finesse-first";
        assert(hit.id == 0 && hit.k == (first ? 1U : 3U));
        // Each changed row keeps its first order statistic. A contiguous
        // grouping would lose every hit, but column zero still matches.
        idx.insert(1, {10, 21, 31, 40, 51, 61, 70, 81, 91, 100, 111, 121}, 0, 0, 0);
        hit = idx.search(query);
        assert(hit.id == (first ? 1U : 0U));
        idx.insert(2, query, 0, 0, 0);
        for (int i = 0; i < 10; ++i) assert(idx.search(query).id == 2);
    }
}

// Reconstruct sampled values independently, then maximize per transform
// (Odess) or per populated high-prefix bin (Argus).
inline void gear_maxima(const std::vector<unsigned char>& bytes) {
    std::vector<uint32_t> samples;
    uint32_t hash = 0;
    for (const auto b : bytes) {
        hash = (hash >> 1) + G[b];
        if (!(hash & 0x2ac6U)) samples.push_back(hash);
    }
    assert(!samples.empty());
    Config c;
    for (const auto* name : {"odess-first", "odess-best", "argus"}) {
        c.scheme = name;
        const bool argus = c.scheme == "argus";
        c.argus_bins = 19; // greater than both FEATURE_NUM and the old prefix range
        const size_t count = argus ? c.argus_bins : c.features;
        Features expected(count, 0);
        std::vector<uint8_t> populated(count, 0);
        std::mt19937 gen(922);
        for (size_t i = 0; i < count; ++i) {
            const uint64_t mul = gen() | 1U, add = gen();
            for (auto fp : samples) {
                if (argus && (fp >> 16) % count != i) continue;
                populated[i] = 1;
                expected[i] = std::max(expected[i], static_cast<uint32_t>(mul * fp + add));
            }
        }
        FeatureExtractor extractor(c);
        if (argus) {
            std::vector<uint8_t> valid;
            const auto actual = extractor.extract(bytes.data(), bytes.size(), &valid);
            assert(valid == populated && actual == expected);
            assert(std::find(valid.begin() + 16, valid.end(), 1) != valid.end());
            const unsigned char zero = 0;
            assert(extractor.extract(&zero, 1, &valid).empty());
            assert(std::none_of(valid.begin(), valid.end(), [](uint8_t x) { return x; }));
        } else {
            assert(extractor.extract(bytes.data(), bytes.size()) == expected);
        }
    }
}

inline void argus() {
    Config c;
    c.scheme = "argus";
    c.argus_bins = 4;
    c.bucket_cap = 2;
    BaselineIndex idx(c);
    const Features q{0, 10, 20, 0};
    idx.prepare(q, {1, 1, 0, 0});
    idx.insertPrepared(0, 0, {});
    assert(idx.bucketCount() == 2);
    // A populated zero is legal. An absent bin with the same value must
    // contribute neither a key nor a vote, even in a different table.
    idx.prepare(q, {1, 0, 0, 0});
    assert(idx.searchPrepared().id == 0);
    idx.prepare(q, {0, 0, 0, 1});
    assert(idx.searchPrepared().id == no_id);
    for (uint32_t i = 100; i < 200; ++i) {
        idx.prepare({i, i, i, i}, {1, 1, 1, 1});
        assert(idx.searchPrepared().id == no_id);
    }
    assert(idx.bucketCount() == 2);
    idx.prepare(q, {0, 1, 1, 0});
    idx.insertPrepared(1, 0, {});
    idx.prepare(q, {1, 0, 0, 0});
    idx.insertPrepared(2, 0, {});
    for (int i = 0; i < 20; ++i) {
        idx.prepare(q, {1, 1, 1, 0});
        const auto tied = idx.searchPrepared();
        assert(tied.k == 2 && tied.id == 1 && tied.checks == 5);
    }
    // Wrap only table 0. The losing candidate still has a vote in table 1.
    idx.prepare(q, {1, 0, 0, 0});
    idx.insertPrepared(3, 0, {});
    assert(idx.stats().evicted == 1 && idx.stats().cap == 2);
    assert(idx.searchPrepared().id == 3);
    idx.prepare(q, {1, 1, 1, 0});
    idx.insertPrepared(4, 1, {});
    const auto best = idx.searchPrepared();
    assert(best.id == 1 && best.k == 2 && best.checks == 5);
    assert(idx.stats().skipped == 1 && idx.bucketCount() == 3);
    idx.prepare(q, {0, 0, 0, 0});
    assert(idx.searchPrepared().id == no_id);
    idx.insertPrepared(5, 0, {});
    assert(idx.stats().skipped == 2 && idx.bucketCount() == 3);

    // Grow and reuse the vote directory. All IDs share low bits, forcing
    // collisions during rehash. Even a full match must scan the whole suffix.
    c.bucket_cap = 40;
    BaselineIndex crowded(c);
    for (Id id = 0; id < 50; ++id) {
        crowded.prepare(q, {1, 1, 1, 1});
        crowded.insertPrepared(id * 128, 0, {});
    }
    for (int i = 0; i < 3; ++i) {
        const auto full = crowded.searchPrepared();
        assert(full.id == 49 * 128 && full.k == 4 && full.checks == 160);
    }
    assert(crowded.longestBucket() == 40 && crowded.stats().evicted == 40);
}

inline void palantir() {
    const Features q{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    uint32_t salt = 0;
    const auto columns = [&](size_t stride, size_t first, size_t count) {
        auto v = q;
        salt += 100;
        for (size_t i = 0; i < v.size(); ++i)
            if (i % stride < first || i % stride >= first + count) v[i] += salt;
        return v;
    };
    for (const auto* name : {"palantir-first", "palantir-best"}) {
        Config c;
        c.scheme = name;
        const bool first = c.scheme == "palantir-first";
        for (size_t stride : {3, 4, 6}) {
            const size_t tier = stride == 3 ? 1 : stride == 4 ? 2 : 3;
            BaselineIndex idx(c);
            // Disjoint SFs can coexist even with selective Tier-1 insertion.
            idx.insert(0, columns(stride, 1, 2), 0, 0, 0);
            idx.insert(1, columns(stride, 0, 1), 0, 0, 0);
            idx.prepare(q);
            const auto hit = idx.searchPrepared();
            assert(hit.tier == tier && hit.id == (first ? 1U : 0U));
            assert(hit.k == (first ? 1U : 2U));
            idx.insertPrepared(2, 0, hit);
            assert(idx.stats().inserted == (tier == 1 ? 2U : 3U));
            assert(idx.search(q).id == (tier == 1 ? hit.id : 2U));
            BaselineIndex tie(c);
            tie.insert(0, columns(stride, 0, 1), 0, 0, 0);
            tie.insert(1, columns(stride, 1, 1), 0, 0, 0);
            assert(tie.search(q).id == (first ? 0U : 1U));
        }
        BaselineIndex idx(c);
        idx.insert(0, columns(4, 0, 1), 0, 0, 0);
        idx.insert(1, columns(6, 0, 3), 0, 0, 0);
        assert(idx.search(q).tier == 2 && idx.search(q).id == 0);
        idx.insert(2, columns(3, 0, 1), 0, 0, 0);
        idx.insert(3, columns(4, 0, 3), 0, 0, 0);
        assert(idx.search(q).tier == 1 && idx.search(q).id == 2);
        BaselineIndex limited(c);
        limited.insert(0, q, 1, 0, 0);
        assert(limited.search(q).id == no_id);
        c.max_chain_depth = 0;
        BaselineIndex unlimited(c);
        unlimited.insert(0, q, 5, 0, 0);
        assert(unlimited.search(q).id == 0);
    }
}

inline void adaptive() {
    Config c;
    c.scheme = "ada-bepro";
    c.features = 5;
    AdaControl ctrl(c);
    Match m;
    m.k = 3; // tag passes the gate but the candidate is absent
    assert(!ctrl.admit(m));
    ctrl.feedback(m, 1000, std::nullopt, false);
    assert(ctrl.benefit() == 2 && ctrl.insertion() == 4 && !ctrl.observations());
    m.id = 0;
    ctrl.feedback(m, 1000, std::nullopt, false); // codec failure
    assert(ctrl.benefit() == 2 && ctrl.insertion() == 4 && !ctrl.observations());
    m.k = 1;
    assert(!ctrl.admit(m));
    ctrl.feedback(m, 1000, std::nullopt, false);
    assert(ctrl.benefit() == 1.5 && ctrl.insertion() == 4);
    assert(ctrl.global() == 0 && ctrl.observations() == 0);
    m.k = 2;
    assert(ctrl.admit(m));
    ctrl.feedback(m, 1000, 100, true);
    assert(ctrl.benefit() == 1.25 && ctrl.insertion() == 3);
    assert(std::abs(ctrl.global() - 0.9) < 1e-12 && ctrl.observations() == 1);
    m.k = 4;
    ctrl.feedback(m, 2000, 1000, true);
    assert(ctrl.benefit() == 2.625 && ctrl.insertion() == 3.5);
    const double weighted = 1900.0 / 3000;
    assert(std::abs(ctrl.global() - weighted) < 1e-12);
    m.k = 3;
    ctrl.feedback(m, 1000, 980, false);
    assert(ctrl.observations() == 3 && ctrl.benefit() == 2.8125);
    assert(ctrl.insertion() == 3.5 && std::abs(ctrl.global() - weighted) < 1e-12);

    // Ada grows its search limit only on overflow. At monitor+1 it
    // preserves that suffix for this search and halves the next limit.
    c.features = 3;
    c.monitor = 2;
    BaselineIndex idx(c);
    for (uint32_t i = 0; i < 6; ++i) idx.insert(i, {7, 10 + i, 50 + i}, 0, 0, 0);
    for (size_t checks : {1, 2, 3, 2, 3}) {
        const auto match = idx.search({7, 88, 99});
        assert(match.id == 5 && match.k == 1 && match.checks == checks);
    }
    assert(idx.stats().evicted == 3);
}
}  // namespace baseline_tests

inline void test_journal_baselines() {
    using namespace journal;
    std::mt19937 gen(701);
    std::vector<unsigned char> bytes(8192);
    for (auto& b : bytes) b = static_cast<unsigned char>(gen());
    Config cfg;
    const auto gear = FeatureExtractor(cfg).extract(bytes.data(), bytes.size());
    assert(gear.size() == 12);
    baseline_tests::finesse(bytes);
    baseline_tests::gear_maxima(bytes);
    baseline_tests::argus();
    baseline_tests::palantir();
    baseline_tests::adaptive();
    for (const auto* name : {"palantir-first", "palantir-best", "gear-bestfit", "ipdps-bepro", "ada-bepro"}) {
        cfg.scheme = name;
        assert(FeatureExtractor(cfg).extract(bytes.data(), bytes.size()) == gear);
    }
    cfg.odess_direction = "min";
    for (const auto* name : {"odess-first", "odess-best"}) {
        cfg.scheme = name;
        assert(FeatureExtractor(cfg).extract(bytes.data(), bytes.size()) == gear);
    }

    // Compare rolling, single-window and short-block results with the
    // existing Rabin+MAX implementation, including its seed and affine map.
    bepro::BruteSimDelta reference(32, 12);
    for (const auto* name : {"ntrans-first", "ntrans-best", "bepro-j"}) {
        cfg.scheme = name;
        cfg.extractor = "rabin";
        FeatureExtractor extractor(cfg);
        for (int n : {1, 11, 12, 31, 32, 33, 383, 384, 385, 8192}) {
            // Separate allocations expose whole-block overreads to ASan.
            const std::vector<unsigned char> exact(bytes.begin(), bytes.begin() + n);
            assert(extractor.extract(exact.data(), n) == reference.computeFeatures(exact.data(), n));
        }
    }

    cfg = Config{};
    const unsigned char zero = 0;
    assert(FeatureExtractor(cfg).extract(&zero, 1).empty());
    for (auto name : {"palantir-first", "palantir-best", "odess-first", "odess-best"}) {
        cfg.scheme = name;
        BaselineIndex idx(cfg);
        const auto empty = FeatureExtractor(cfg).extract(&zero, 1);
        assert(empty.empty());
        idx.insert(0, empty, 0, 0, 0);
        assert(idx.search(empty).id == no_id && !idx.bucketCount());
        assert(idx.stats().skipped == 1 && !idx.stats().inserted);
    }
    cfg.scheme = "ipdps-bepro";
    assert(FeatureExtractor(cfg).extract(&zero, 1) == Features(cfg.features, UINT32_MAX));

    // The newest hit in SF0 is not the highest-scoring candidate.
    cfg.features = 6;
    cfg.sf_width = 2;
    for (const auto* name : {"odess-first", "odess-best", "ntrans-first", "ntrans-best"}) {
        cfg.scheme = name;
        BaselineIndex index(cfg);
        // N-Trans uses adjacent pairs. Odess hashes the transposed pairs.
        const auto layout = [&](Features f) {
            if (cfg.scheme.find("odess") == 0) return Features{f[0], f[2], f[4], f[1], f[3], f[5]};
            return f;
        };
        const Features query = layout({11, 12, 21, 22, 31, 32});
        assert(index.search(query).id == no_id);
        index.insert(0, layout({91, 92, 21, 22, 31, 32}), 0, 0, 0);
        index.insert(1, layout({11, 12, 21, 22, 31, 39}), 0, 0, 0);
        index.insert(2, layout({11, 12, 21, 29, 31, 39}), 0, 0, 0);
        index.insert(3, query, 1, 0, 0);
        index.insert(4, {}, 0, 0, 0);
        const auto match = index.search(query);
        if (cfg.scheme.find("first") != std::string::npos) {
            assert(match.id == 2 && match.k == 1 && match.checks == 1);
        } else {
            assert(match.id == 1 && match.k == 2 && match.checks == 5);
        }
        const auto s = index.stats();
        assert(s.skipped == 2 && s.inserted == 3 && s.estimated > s.logical);
        assert(index.search({}).id == no_id);
        assert(index.search(layout({11, 10, 21, 20, 31, 30})).id == no_id);
        assert(index.ranked().empty());
        if (cfg.scheme == "ntrans-best") {
            // All three SF lists exist but have an empty intersection.
            BaselineIndex split(cfg);
            split.insert(0, {11, 12, 0, 0, 0, 0}, 0, 0, 0);
            split.insert(1, {0, 0, 21, 22, 0, 0}, 0, 0, 0);
            split.insert(2, {0, 0, 0, 0, 31, 32}, 0, 0, 0);
            const auto tied = split.search(query);
            assert(tied.k == 1 && tied.id == 2 && tied.checks == 3);
        }
    }

    cfg = Config{};
    cfg.scheme = "gear-bestfit";
    cfg.features = 3;
    cfg.max_chain_depth = 0;
    BaselineIndex oracle(cfg);
    oracle.insert(0, {1, 2, 3}, 0, 0, 0);
    oracle.insert(1, {1, 2, 4}, 1, 0, 0);
    oracle.insert(2, {4, 2, 3}, 2, 0, 0);
    oracle.insert(3, {1, 2, 3}, 3, 0, 0);
    oracle.insert(4, {4, 5, 6}, 0, 0, 0);
    const auto best = oracle.search({1, 2, 3});
    assert(best.id == 3 && best.k == 3 && best.checks == 10);
    assert((oracle.ranked() == std::vector<Id>{3, 0, 2, 1}));
    assert(oracle.search({8, 8, 8}).id == no_id && oracle.ranked().empty());

    // The IPDPS comparison must retain both sides of the inclusive insert
    // threshold as well as the sawtooth shared across a table's buckets.
    cfg.scheme = "ipdps-bepro";
    cfg.features = 1;
    cfg.monitor = 2;
    cfg.insert_threshold = 1;
    BaselineIndex legacy(cfg);
    for (Id i = 0; i < 5; ++i) legacy.insert(i, {7}, 0, 1, 0);
    legacy.insert(5, {7}, 0, 2, 0);
    legacy.insert(6, {8}, 0, 1, 0);
    legacy.insert(7, {8}, 0, 1, 0);
    assert(legacy.stats().skipped == 1);
    assert(legacy.search({8}).id == 7);  // table limit 1 -> 2
    assert(legacy.search({8}).id == 7);  // table limit 2 -> 3
    const auto before = legacy.stats();
    assert(legacy.search({7}).id == 4);  // table limit 3 -> 1
    const auto after = legacy.stats();
    assert(after.evicted == 4 && before.logical - after.logical == 4 * sizeof(Id));
    assert(before.estimated == after.estimated);  // vector::erase keeps capacity
    assert(legacy.search({8}).id == 7);

    // Compare the conference branch's actual Gear extraction, table limits,
    // and eviction decisions as partial matches change across versions.
    cfg.features = 5;
    cfg.insert_threshold = 4;
    cfg.monitor = 8;
    bepro::BeProIndex conference(32, 5, 8);
    BaselineIndex paired(cfg);
    FeatureExtractor shared(cfg);
    for (int id = 0; id < 300; ++id) {
        auto version = bytes;
        const size_t start = gen() % 6000;
        for (size_t j = 0; j < 1500; ++j)
            version[start + j] = static_cast<unsigned char>(gen());
        int k = 0;
        conference.request(version.data(), k, static_cast<int>(version.size()));
        const auto f = shared.extract(version.data(), version.size());
        const Match m = paired.search(f);
        assert(m.k == static_cast<size_t>(k));
        if (k <= 4) conference.insert(id);
        paired.insert(id, f, 0, m.k, 0);
        assert(paired.stats().inserted == conference.getInsertCount());
        assert(paired.stats().evicted == conference.getErasedEntries());
    }
    assert(paired.stats().evicted > 0);
}
