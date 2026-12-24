#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

#include "bePro/journal_ada.h"
#include "bePro/journal_features.h"
#include "util/xxhash.h"

namespace journal {

// Reuse both the entries and the open-addressed directory. Clearing touches
// only votes in this query, even after a single very large bucket.
class BaselineVotes {
    struct Vote {
        Id id;
        size_t count, rank, slot;
    };
    std::vector<Vote> votes_;
    std::vector<size_t> slots_;  // zero or index + 1
    std::vector<std::pair<size_t, Id>> order_;

    size_t locate(Id id) const {
        const size_t mask = slots_.size() - 1;
        // Similar versions can be spaced a power of two IDs apart.
        const uint64_t mixed = id * UINT64_C(0x9e3779b97f4a7c15);
        size_t i = static_cast<size_t>(mixed ^ (mixed >> 32)) & mask;
        while (slots_[i] && votes_[slots_[i] - 1].id != id) i = (i + 1) & mask;
        return i;
    }
    void grow() {
        slots_.assign(slots_.empty() ? 16 : slots_.size() * 2, 0);
        for (size_t i = 0; i < votes_.size(); ++i) {
            Vote& v = votes_[i];
            v.slot = locate(v.id);
            slots_[v.slot] = i + 1;
        }
    }
public:
    void clear() {
        for (const auto& v : votes_) slots_[v.slot] = 0;
        votes_.clear();
    }
    void credit(Id id, Match& best) {
        if (votes_.size() * 2 >= slots_.size()) grow();
        const size_t slot = locate(id);
        if (!slots_[slot]) {
            votes_.push_back({id, 0, best.checks, slot});
            slots_[slot] = votes_.size();
        }
        Vote& v = votes_[slots_[slot] - 1];
        ++best.checks;
        ++v.count;
        if (v.count > best.k || (v.count == best.k && id > best.id)) {
            best.id = id;
            best.k = v.count;
            best.rank = v.rank;
        }
    }
    void rank(std::vector<Id>& ids, size_t cap = 0) {
        order_.clear();
        order_.reserve(votes_.capacity());
        for (const auto& v : votes_) order_.emplace_back(v.count, v.id);
        if (cap && cap < order_.size()) {
            std::nth_element(order_.begin(), order_.begin() + cap, order_.end(), std::greater<>());
            order_.resize(cap);
        }
        std::sort(order_.begin(), order_.end(), std::greater<>());
        ids.reserve(cap ? std::min(cap, order_.capacity()) : order_.capacity());
        for (const auto& entry : order_) ids.push_back(entry.second);
    }
};

class BaselineIndex {
    struct Bucket {
        std::vector<Id> ids;
        size_t oldest = 0;
        Id newest(size_t rank) const {
            const size_t end = oldest > rank ? oldest : oldest + ids.size();
            return ids[end - rank - 1];
        }
    };
    using Table = std::unordered_map<uint64_t, Bucket>;
    using FirstTable = std::unordered_map<uint64_t, Id>;

    const bool first_, finesse_, odess_, palantir_, argus_, ipdps_, adaptive_, oracle_, sf_;
    const size_t count_, max_depth_, threshold_, lower_, monitor_, cap_, table_count_;
    const size_t oracle_cap_;
    bool prune_oracle_;
    AdaControl ada_;
    std::vector<Table> tables_;
    std::vector<FirstTable> newest_;
    std::vector<size_t> limits_;
    BaselineVotes votes_;
    std::vector<Id> ranked_;
    struct Cursor {
        const Id* begin;
        const Id* end;
        Id newest() const { return end[-1]; }
    };
    std::vector<Cursor> active_;
    std::vector<uint64_t> keys_, group_;
    std::vector<uint8_t> valid_;
    Features sorted_;
    IndexStats stats_;
    size_t buckets_ = 0, longest_ = 0;
    uint64_t capacity_bytes_ = 0;

    // The original programs serialize uint32_t features as uint64_t words.
    void columns(const Features& f, size_t offset, size_t columns, bool contiguous = false) {
        const size_t width = count_ / columns;
        group_.resize(width);
        for (size_t i = 0; i < columns; ++i) {
            for (size_t j = 0; j < width; ++j)
                group_[j] = f[contiguous ? i * width + j : j * columns + i];
            keys_[offset + i] = XXH64(group_.data(), width * sizeof(uint64_t), 0);
        }
    }

    void discardPrefix(Bucket& b, size_t keep) {
        const size_t dropped = b.ids.size() - keep;
        b.ids.erase(b.ids.begin(), b.ids.begin() + static_cast<std::ptrdiff_t>(dropped));
        stats_.evicted += dropped;
        stats_.logical -= dropped * sizeof(Id);
    }
    size_t scanSize(Bucket& b, size_t table) {
        const size_t n = b.ids.size();
        if (!ipdps_ && !adaptive_) return n;
        size_t& limit = limits_[table];
        // Ada trims to the old search length only on strict overflow.
        // IPDPS triggers on equality too and trims to its halved limit.
        if (n < limit || (adaptive_ && n == limit)) return n;
        const size_t take = limit++;
        if (take > monitor_) {
            limit = adaptive_ ? limit / 2 : std::max<size_t>(1, take / 2);
            discardPrefix(b, adaptive_ ? take : limit);
        }
        return std::min(take, b.ids.size());
    }

    Match searchOracle() {
        Match best;
        size_t planned = 0;
        active_.clear();
        for (size_t i = 0; i < table_count_; ++i) {
            const auto hit = tables_[i].find(keys_[i]);
            if (hit == tables_[i].end()) continue;
            const auto& ids = hit->second.ids;
            active_.push_back({ids.data(), ids.data() + ids.size()});
            planned += ids.size();
        }
        std::sort(active_.begin(), active_.end(), [](Cursor a, Cursor b) {
            return a.end - a.begin < b.end - b.begin;
        });
        // Visit IDs in descending order, so a later tie cannot win. With R
        // lists left, a winner needs a hit in the first R-k (rare-first).
        // The last k lists alone can only tie. Skip their IDs above the pivot.
        while (active_.size() > best.k) {
            const size_t prefix = active_.size() - best.k;
            Id pivot = active_[0].newest();
            for (size_t i = 1; i < prefix; ++i)
                pivot = std::max(pivot, active_[i].newest());
            size_t hits = 0, live = 0;
            for (auto cur : active_) {
                if (cur.newest() > pivot)
                    cur.end = std::upper_bound(cur.begin, cur.end, pivot);
                if (cur.end != cur.begin && cur.newest() == pivot) {
                    --cur.end;
                    ++hits;
                }
                if (cur.end != cur.begin) active_[live++] = cur;
            }
            active_.resize(live);
            if (hits > best.k) {
                best.id = pivot;
                best.k = hits;
                best.rank = best.checks;
            }
            best.checks += hits;
        }
        best.pruned = planned - best.checks;
        return best;
    }

    Match searchTier(size_t begin, size_t end, size_t tier, bool rank_all) {
        Match best;
        votes_.clear();
        for (size_t i = begin; i < end; ++i) {
            if (argus_ && !valid_[i]) continue;
            if (first_) {
                const auto hit = newest_[i].find(keys_[i]);
                if (hit != newest_[i].end()) return {hit->second, 1, 0, 1, 0, tier};
                continue;
            }
            const auto hit = tables_[i].find(keys_[i]);
            if (hit == tables_[i].end()) continue;
            Bucket& b = hit->second;
            const size_t limit = scanSize(b, i);
            best.tier = tier;
            for (size_t j = 0; j < limit; ++j) {
                votes_.credit(b.newest(j), best);
                // Argus accounts for every retained entry, including ties.
                if (!argus_ && !oracle_ && best.k == end - begin) return best;
            }
        }
        if (oracle_ && rank_all) votes_.rank(ranked_, oracle_cap_);
        return best;
    }

public:
    explicit BaselineIndex(const Config& c)
        : first_(c.scheme == "ntrans-first" || c.scheme == "odess-first" ||
                 c.scheme == "finesse-first" || c.scheme == "palantir-first"),
          finesse_(isFinesse(c)), odess_(isOdess(c)), palantir_(isPalantir(c)),
          argus_(c.scheme == "argus"), ipdps_(c.scheme == "ipdps-bepro"),
          adaptive_(c.scheme == "ada-bepro"), oracle_(c.scheme == "gear-bestfit"),
          sf_(usesSuperFeatures(c)), count_(featureCount(c)), max_depth_(c.max_chain_depth),
          threshold_(c.insert_threshold), lower_(c.lower), monitor_(c.monitor), cap_(c.bucket_cap),
          table_count_(c.scheme == "dedup-lz4" || c.scheme == "bepro-j" ? 0 :
                       palantir_ ? 13 : sf_ ? c.sf_count : count_),
          oracle_cap_(c.oracle_max_candidates), prune_oracle_(oracle_ && c.prune),
          ada_(c), tables_(first_ ? 0 : table_count_), newest_(first_ ? table_count_ : 0),
          limits_(ipdps_ || adaptive_ ? table_count_ : 0, 1) {
        if (!cap_ || !monitor_) throw std::invalid_argument("invalid bucket cap or monitor");
        stats_.cap = first_ ? 1 : argus_ ? cap_ : 0;
    }

    // Compute and cache the complete key set once in the feature stage. The
    // same keys are used after encoding even if the candidate was rejected.
    void prepare(const Features& f, const std::vector<uint8_t>& valid = {}) {
        keys_.clear();
        if (f.empty() || !table_count_) return;
        if (f.size() != count_) throw std::invalid_argument("feature count mismatch");
        if (argus_) {
            if (valid.size() != count_) throw std::invalid_argument("invalid Argus mask");
            if (std::none_of(valid.begin(), valid.end(), [](uint8_t x) { return x != 0; })) return;
            valid_ = valid;
        }
        keys_.resize(table_count_);
        if (palantir_) {
            columns(f, 0, 3);
            columns(f, 3, 4);
            columns(f, 7, 6);
        } else if (finesse_) {
            sorted_ = f;
            for (size_t start = 0; start < count_; start += table_count_)
                std::sort(sorted_.begin() + start, sorted_.begin() + start + table_count_);
            columns(sorted_, 0, table_count_);
        } else if (sf_) columns(f, 0, table_count_, !odess_);
        else std::copy(f.begin(), f.end(), keys_.begin());
    }

    Match searchPrepared(bool rank_all = true) {
        ranked_.clear();
        if (keys_.empty()) return {};
        if (prune_oracle_ && !rank_all) return searchOracle();
        if (!palantir_) return searchTier(0, table_count_, 0, rank_all);
        Match m = searchTier(0, 3, 1, false);
        if (m.id == no_id) m = searchTier(3, 7, 2, false);
        if (m.id == no_id) m = searchTier(7, 13, 3, false);
        return m;
    }

    bool admit(const Match& m) const {
        if (adaptive_) return ada_.admit(m);
        return m.id != no_id && (!ipdps_ || m.k >= lower_);
    }

    void insertPrepared(Id id, size_t depth, const Match& m) {
        if (keys_.empty() || (max_depth_ && depth >= max_depth_) ||
            (palantir_ && m.tier == 1) || (ipdps_ && m.k > threshold_) ||
            (adaptive_ && m.k > ada_.insertion())) {
            ++stats_.skipped;
            return;
        }
        for (size_t i = 0; i < table_count_; ++i) {
            if (argus_ && !valid_[i]) continue;
            if (first_) {
                if (newest_[i].insert_or_assign(keys_[i], id).second) {
                    ++buckets_;
                    stats_.logical += sizeof(uint64_t) + sizeof(Id);
                    longest_ = 1;
                } else ++stats_.evicted;
                continue;
            }
            auto entry = tables_[i].try_emplace(keys_[i]);
            if (entry.second) {
                ++buckets_;
                stats_.logical += sizeof(uint64_t);
            }
            Bucket& b = entry.first->second;
            // Pipeline IDs increase strictly. Fall back for other callers.
            if (prune_oracle_ && !b.ids.empty() && b.ids.back() >= id) prune_oracle_ = false;
            if (argus_ && b.ids.size() == cap_) {
                b.ids[b.oldest] = id;
                if (++b.oldest == cap_) b.oldest = 0;
                ++stats_.evicted;
            } else {
                const size_t old = b.ids.capacity();
                if (argus_ && b.ids.size() == old)
                    b.ids.reserve(std::min(cap_, old ? 2 * old : 1));
                b.ids.push_back(id);
                capacity_bytes_ += (b.ids.capacity() - old) * sizeof(Id);
                stats_.logical += sizeof(Id);
                longest_ = std::max(longest_, b.ids.size());
            }
        }
        ++stats_.inserted;
    }

    // Convenience calls for dense single-tier indexes. The pipeline passes
    // the full Match to insertPrepared to preserve Palantir's tier decision.
    Match search(const Features& f, bool rank_all = true) {
        prepare(f);
        return searchPrepared(rank_all);
    }
    void insert(Id id, const Features& f, size_t depth, size_t k, double /*gain*/) {
        prepare(f);
        Match m;
        m.k = k;
        if (palantir_) m = searchPrepared();
        insertPrepared(id, depth, m);
    }
    AdaControl& ada() { return ada_; }
    const std::vector<Id>& ranked() const { return ranked_; }
    size_t bucketCount() const { return buckets_; }
    size_t longestBucket() const { return longest_; }
    IndexStats stats() const {
        IndexStats result = stats_;
        result.estimated = capacity_bytes_ + tables_.capacity() * sizeof(Table) +
                           newest_.capacity() * sizeof(FirstTable) + limits_.capacity() * sizeof(size_t);
        for (const auto& table : tables_)
            result.estimated += table.bucket_count() * sizeof(void*) +
                table.size() * (sizeof(Table::value_type) + 2 * sizeof(void*));
        for (const auto& table : newest_)
            result.estimated += table.bucket_count() * sizeof(void*) +
                table.size() * (sizeof(FirstTable::value_type) + 2 * sizeof(void*));
        return result;
    }
};
}  // namespace journal
