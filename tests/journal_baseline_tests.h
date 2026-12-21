#pragma once

#include <cassert>
#include <random>

#include "bePro/baselines.h"
#include "bePro/bepro_index.h"
#include "bePro/best_fit.h"

inline void test_journal_baselines() {
    using namespace journal;
    std::mt19937 gen(701);
    std::vector<unsigned char> bytes(8192);
    for (auto& b : bytes) b = static_cast<unsigned char>(gen());
    Config cfg;
    const auto gear = FeatureExtractor(cfg).extract(bytes.data(), bytes.size());
    assert(gear.size() == 12);
    for (const auto* name : {"odess-first", "odess-best", "gear-bestfit", "ipdps-bepro"}) {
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
        for (int n : {1, 31, 32, 33, 8192}) {
            assert(extractor.extract(bytes.data(), n) == reference.computeFeatures(bytes.data(), n));
        }
    }

    cfg = Config{};
    const unsigned char zero = 0;
    assert(FeatureExtractor(cfg).extract(&zero, 1).empty());
    cfg.scheme = "ipdps-bepro";
    assert(FeatureExtractor(cfg).extract(&zero, 1) == Features(cfg.features, UINT32_MAX));

    // The newest hit in SF0 is not the highest-scoring candidate.
    const Features query{11, 12, 21, 22, 31, 32};
    cfg.sf_width = 2;
    for (const auto* name : {"odess-first", "odess-best", "ntrans-first", "ntrans-best"}) {
        cfg.scheme = name;
        BaselineIndex index(cfg);
        assert(index.search(query).id == no_id);
        index.insert(0, {91, 92, 21, 22, 31, 32}, 0, 0, 0);
        index.insert(1, {11, 12, 21, 22, 31, 39}, 0, 0, 0);
        index.insert(2, {11, 12, 21, 29, 31, 39}, 0, 0, 0);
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
        assert(index.search({11, 10, 21, 20, 31, 30}).id == no_id);
        assert(index.ranked().empty());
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
