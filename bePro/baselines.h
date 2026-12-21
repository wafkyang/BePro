#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <random>
#include <stdexcept>
#include <unordered_map>
#include <vector>

#include "bePro/journal_types.h"
#include "util/gear_ranbd.h"
#include "util/xxhash.h"

namespace journal {

inline bool usesSuperFeatures(const Config& cfg) {
    return cfg.scheme == "ntrans-first" || cfg.scheme == "ntrans-best" ||
           cfg.scheme == "odess-first" || cfg.scheme == "odess-best";
}

inline size_t featureCount(const Config& cfg) {
    if (!usesSuperFeatures(cfg)) return cfg.features;
    if (!cfg.sf_count || !cfg.sf_width || cfg.sf_count > SIZE_MAX / cfg.sf_width)
        throw std::invalid_argument("invalid super-feature dimensions");
    return cfg.sf_count * cfg.sf_width;
}

// The raw vector is shared by all retrieval policies. Only the SF baselines
// group it, so changing a retrieval policy never changes the affine family.
class FeatureExtractor {
public:
    explicit FeatureExtractor(const Config& cfg)
        : rabin_(cfg.scheme == "ntrans-first" || cfg.scheme == "ntrans-best" ||
                 (cfg.scheme == "bepro-j" && cfg.extractor == "rabin")),
          legacy_(cfg.scheme == "ipdps-bepro"), window_(cfg.window_size),
          multiplier_(featureCount(cfg)), offset_(multiplier_.size()) {
        if (window_ == 0 || multiplier_.empty())
            throw std::invalid_argument("zero window or feature count");
        std::mt19937 gen(922);
        for (size_t i = 0; i < multiplier_.size(); ++i) {
            multiplier_[i] = gen() | 1U;
            offset_[i] = gen();
        }
        if (rabin_) {
            for (size_t i = 1; i < window_; ++i) power_ = (power_ * base) % modulus;
        }
    }

    Features extract(const unsigned char* data, size_t len) const {
        if (!data || !len) return {};
        Features result(multiplier_.size(), rabin_ ? 0U : UINT32_MAX);
        if (rabin_) {
            const size_t width = std::min(window_, len);
            uint64_t fp = 0;
            for (size_t i = 0; i < width; ++i) fp = (fp * base + data[i]) % modulus;
            for (size_t end = width;; ++end) {
                update<true>(result, static_cast<uint32_t>(fp));
                if (end == len) break;
                const auto out = (data[end - width] * power_) % modulus;
                fp = ((fp + modulus - out) * base + data[end]) % modulus;
            }
        } else {
            uint32_t hash = 0;
            bool sampled = false;
            for (size_t i = 0; i < len; ++i) {
                hash = (hash >> 1) + G[data[i]];
                if ((hash & 0x2ac6U) == 0U) {
                    sampled = true;
                    update<false>(result, hash);
                }
            }
            // Preserve the conference implementation's sentinel only in its
            // own baseline. Else a sample-free block has no searchable keys.
            if (!sampled && !legacy_) return {};
        }
        return result;
    }

private:
    template<bool maximum>
    void update(Features& values, uint32_t fp) const {
        for (size_t i = 0; i < values.size(); ++i) {
            const uint32_t h = multiplier_[i] * fp + offset_[i];  // mod 2^32
            if constexpr (maximum) values[i] = std::max(values[i], h);
            else values[i] = std::min(values[i], h);
        }
    }

    static constexpr uint64_t base = 37, modulus = 1000000007;
    bool rabin_, legacy_;
    size_t window_;
    uint64_t power_ = 1;
    Features multiplier_, offset_;
};

class BaselineIndex {
    using Bucket = std::vector<Id>;
    using Table = std::unordered_map<uint64_t, Bucket>;
    struct Score {
        size_t count = 0;
        size_t rank = 0;
    };

public:
    explicit BaselineIndex(const Config& cfg)
        : sf_(usesSuperFeatures(cfg)), first_(cfg.scheme == "ntrans-first" ||
                                             cfg.scheme == "odess-first"),
          legacy_(cfg.scheme == "ipdps-bepro"), oracle_(cfg.scheme == "gear-bestfit"),
          width_(sf_ ? cfg.sf_width : 1), count_(featureCount(cfg)),
          max_depth_(cfg.max_chain_depth), threshold_(cfg.insert_threshold),
          monitor_(cfg.monitor), tables_(cfg.scheme == "dedup-lz4" ? 0 : count_ / width_),
          limits_(legacy_ ? tables_.size() : 0, 1) {}

    Match search(const Features& f, bool rank_all = true) {
        Match best;
        ranked_.clear();
        scores_.clear();
        if (f.empty() || tables_.empty()) return best;
        validate(f);
        for (size_t i = 0; i < tables_.size(); ++i) {
            auto it = tables_[i].find(key(f, i));
            if (it == tables_[i].end()) continue;
            Bucket& b = it->second;
            if (first_) return {b.back(), 1, 0, 1, 0};
            const size_t limit = legacy_ ? ilb(b, i) : b.size();
            for (size_t j = 0; j < limit; ++j) {
                const Id id = b[b.size() - 1 - j];
                auto& score = scores_[id];
                if (!score.count) score.rank = best.checks;
                ++best.checks;
                ++score.count;
                if (score.count > best.k || (score.count == best.k && id > best.id)) {
                    best.id = id;
                    best.k = score.count;
                    best.rank = score.rank;
                }
                // Full matches are encountered newest first in the final
                // table. A diagnostic needs the rest of the ranking too.
                if (!(oracle_ && rank_all) && best.k == tables_.size()) return best;
            }
        }
        if (oracle_ && rank_all) {
            ranked_.reserve(scores_.size());
            for (const auto& entry : scores_) ranked_.push_back(entry.first);
            std::sort(ranked_.begin(), ranked_.end(), [this](Id a, Id b) {
                const auto x = scores_.at(a).count, y = scores_.at(b).count;
                return x == y ? a > b : x > y;
            });
        }
        return best;
    }

    const std::vector<Id>& ranked() const { return ranked_; }

    void insert(Id id, const Features& f, size_t depth, size_t k, double /*gain*/) {
        if (tables_.empty() || f.empty() || (max_depth_ && depth >= max_depth_) ||
            (legacy_ && k > threshold_)) {
            ++stats_.skipped;
            return;
        }
        validate(f);
        for (size_t i = 0; i < tables_.size(); ++i) {
            auto& b = tables_[i][key(f, i)];
            if (first_ && !b.empty()) {
                b.back() = id;
                ++stats_.evicted;
            } else {
                if (b.empty()) stats_.logical += sizeof(Table::key_type);
                const size_t old = b.capacity();
                b.push_back(id);
                capacity_bytes_ += (b.capacity() - old) * sizeof(Id);
                stats_.logical += sizeof(Id);
            }
        }
        ++stats_.inserted;
    }

    IndexStats stats() const {
        IndexStats result = stats_;
        result.estimated = capacity_bytes_ + tables_.capacity() * sizeof(Table)
                           + limits_.capacity() * sizeof(size_t);
        for (const auto& table : tables_) {
            result.estimated += table.bucket_count() * sizeof(void*) +
                table.size() * (sizeof(Table::value_type) + 2 * sizeof(void*));
        }
        if (first_) result.cap = 1;
        return result;
    }

private:
    void validate(const Features& f) const {
        if (f.size() != count_) throw std::invalid_argument("feature count mismatch");
    }

    uint64_t key(const Features& f, size_t i) const {
        if (!sf_) return f[i];
        return XXH64(f.data() + i * width_, width_ * sizeof(uint32_t), 0);
    }

    // The intentionally table-wide sawtooth and destructive half-window
    // reproduce the IPDPS ILB. The new journal index never calls this code.
    size_t ilb(Bucket& b, size_t table) {
        size_t& limit = limits_[table];
        const size_t n = std::min(b.size(), limit);
        if (n == limit) {
            ++limit;
            if (n > monitor_) {
                limit = std::max<size_t>(1, n / 2);
                const size_t dropped = b.size() - limit;
                b.erase(b.begin(), b.begin() + static_cast<std::ptrdiff_t>(dropped));
                stats_.evicted += dropped;
                stats_.logical -= dropped * sizeof(Id);
            }
        }
        return std::min(n, b.size());
    }

    bool sf_, first_, legacy_, oracle_;
    size_t width_, count_, max_depth_, threshold_, monitor_;
    std::vector<Table> tables_;
    std::vector<size_t> limits_;
    std::unordered_map<Id, Score> scores_;
    std::vector<Id> ranked_;
    IndexStats stats_;
    uint64_t capacity_bytes_ = 0;
};

}  // namespace journal
