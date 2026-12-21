#pragma once

#include <cassert>
#include <cstdint>
#include <random>

#include "bePro/bepro_journal.h"

inline void test_journal_index() {
    using namespace journal;
    Config c;
    c.features = 4;
    c.bucket_cap = 128;
    c.im = false;
    const Features q{1, 1, 1, 1};
    {
        JournalIndex idx(c);
        // A previously unseen ID can still win on recency when r == best.k.
        idx.insert(0, {1, 1, 2, 2}, 0, 0, 0);
        idx.insert(1, {2, 2, 1, 1}, 0, 0, 0);
        const Match tie = idx.search(q, 4);
        assert(tie.id == 1 && tie.k == 2 && tie.rank == 2);
        assert(idx.search(q, 0).id == no_id);
        assert(idx.search({}, 4).id == no_id);
        idx.insert(2, q, 1, 0, 0);
        assert(idx.stats().skipped == 1 && idx.search(q, 10).id == 1);
    }
    {
        JournalIndex idx(c);
        // A rare triple points to an older exact winner in a wrapped hot bucket.
        for (Id id = 0; id < 190; ++id)
            idx.insert(id, id == 70 ? q : Features{1, 2, 2, 2}, 0, 0, 0);
        const Match hit = idx.search(q, 131);
        assert(hit.id == 70 && hit.k == 4 && hit.rank == 0);
        assert(hit.checks <= 11 && hit.pruned + hit.checks == 131);
        // A binary probe must stay inside the planned suffix.
        const Match miss = idx.search(q, 122);
        assert(miss.id == 70 && miss.k == 3 && miss.pruned > 0);
        assert(idx.search(q, 2).k == 2);
        Config direct = c;
        direct.rare_first = false;
        JournalIndex by_table(direct);
        for (Id id = 0; id < 190; ++id)
            by_table.insert(id, id == 70 ? q : Features{1, 2, 2, 2}, 0, 0, 0);
        assert(by_table.search(q, 2).k == 1);
    }
    {
        Config small = c;
        small.features = 2;
        small.bucket_cap = 3;
        JournalIndex idx(small);
        idx.insert(0, {3, 5}, 0, 0, 0);
        for (Id i = 1; i <= 11; ++i) idx.insert(i, {7, 5}, 0, 0, 0);
        // The old ID survives in the isolated rare bucket only.
        assert(idx.search({3, 6}, 20).id == 0);
        assert(idx.search({3, 5}, 20).id == 11);
        assert(idx.search({3, 5}, 20).k == 1);
        auto s = idx.stats();
        assert(s.inserted == 12 && s.evicted == 17 && s.cap == 3);
        assert(s.logical == 3 * sizeof(uint32_t) + 7 * sizeof(Id));
        assert(s.estimated >= s.logical);
    }
    {
        Config selective = c;
        selective.im = true;
        selective.bucket_cap = 4;
        selective.max_chain_depth = 2;
        JournalIndex idx(selective);
        idx.insert(0, q, 0, 0, 0);
        idx.insert(1, q, 1, 4, 0.5);  // low fill
        idx.insert(2, q, 1, 3, 0.25); // high gain, redundancy and fill
        idx.insert(3, q, 1, 4, 0.1);  // low gain
        idx.insert(4, q, 1, 2, 0.5);  // low k
        idx.insert(5, q, 2, 1, 0);
        idx.insert(6, {}, 0, 0, 0);
        assert(idx.stats().inserted == 4 && idx.stats().skipped == 3);
        assert(idx.search(q, 16).id == 4);
    }
    {
        Config limit = c;
        limit.memory_budget_mb = 1;
        limit.bucket_cap = 4096;
        JournalIndex idx(limit);
        for (Id i = 0; i < 1024; ++i) idx.insert(i, q, 0, 0, 0);
        for (uint32_t i = 2; i <= 5000; ++i) {
            idx.insert(1024 + i, Features(4, i), 0, 0, 0);
            assert(idx.stats().estimated <= 1024 * 1024);
        }
        const auto s = idx.stats();
        assert(s.skipped && s.cap == 1 && s.evicted == 4 * 1023);
        assert(idx.search(q, 4).id == 1023);
        assert(idx.search(Features(4, 5000), 4).id == no_id);
    }
    // Differential search on skewed streams, partial budgets and wrapped rings.
    std::mt19937 random(0xbee5);
    for (bool rare : {false, true}) {
        for (size_t features : {1U, 3U, 6U, 12U}) {
            c.features = features;
            c.rare_first = rare;
            c.bucket_cap = 37;
            JournalIndex idx(c);
            auto sample = [&]() {
                Features f(features);
                for (size_t j = 0; j < features; ++j) f[j] = random() % (1 + j * j);
                return f;
            };
            for (Id id = 0; id < 1200; ++id) {
                const auto target = sample();
                idx.insert(id, target, 0, 0, 0);
                const size_t budget = random() % (features * c.bucket_cap + 1);
                for (const Features& query : {sample(), target}) {
                    const Match fast = idx.search(query, budget);
                    const Match full = idx.search(query, budget, false);
                    assert(fast.id == full.id && fast.k == full.k && fast.rank == full.rank);
                    assert(full.checks <= budget && full.pruned == 0);
                    assert(fast.checks <= full.checks && fast.pruned == full.checks - fast.checks);
                }
            }
        }
    }
}
