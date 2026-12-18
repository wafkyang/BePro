#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include "util/gear_ranbd.h"
#include "util/tools.h"

namespace bepro {

using FeatureType = uint32_t;

enum class IndexMode {
    Full,      // Full BePro: Benefit Filtering + Index Manager + Index Load Balancer
    NoBF,      // Ablation: without Benefit Filtering (lowerThreshold disabled)
    NoILB,     // Ablation: without Index Load Balancer (exhaustive bucket search)
    NoIM,      // Ablation: without Index Manager (insert all blocks, no table eviction)
    Position   // Variant: evict entries older than currentBlockId / 2
};

inline std::string toString(IndexMode mode) {
    switch (mode) {
        case IndexMode::Full:
            return "full";
        case IndexMode::NoBF:
            return "no-bf";
        case IndexMode::NoILB:
            return "no-ilb";
        case IndexMode::NoIM:
            return "no-im";
        case IndexMode::Position:
            return "position";
    }
    return "unknown";
}

inline bool parseIndexMode(const std::string& text, IndexMode& out_mode) {
    if (text == "full" || text == "bepro") {
        out_mode = IndexMode::Full;
        return true;
    }
    if (text == "no-bf" || text == "nobf") {
        out_mode = IndexMode::NoBF;
        return true;
    }
    if (text == "no-ilb" || text == "noilb") {
        out_mode = IndexMode::NoILB;
        return true;
    }
    if (text == "no-im" || text == "noim") {
        out_mode = IndexMode::NoIM;
        return true;
    }
    if (text == "position" || text == "pos") {
        out_mode = IndexMode::Position;
        return true;
    }
    return false;
}

class BeProIndex {
public:
    static constexpr uint32_t kDefaultGearMask = 0x2ac6U;  // 1/128 sampling rate
    static constexpr size_t kInitialSearchSize = 1;

    BeProIndex(int window_size,
               int feature_num,
               int monitor_threshold,
               IndexMode mode = IndexMode::Full)
        : mode_(mode),
          window_size_(window_size),
          feature_num_(feature_num),
          monitor_threshold_(monitor_threshold > 0 ? static_cast<size_t>(monitor_threshold) : 1),
          transpose_m_(static_cast<size_t>(feature_num)),
          transpose_a_(static_cast<size_t>(feature_num)),
          current_features_(static_cast<size_t>(feature_num), 0),
          feature_tables_(static_cast<size_t>(feature_num)),
          search_limits_(static_cast<size_t>(feature_num), kInitialSearchSize) {
        std::mt19937 gen(922);
        std::uniform_int_distribution<uint32_t> dist(
            std::numeric_limits<uint32_t>::min(),
            std::numeric_limits<uint32_t>::max());

        for (int i = 0; i < feature_num_; ++i) {
            // Ensure odd multiplier for bijective mod 2^32 affine hashing
            transpose_m_[static_cast<size_t>(i)] = ((dist(gen) >> 1) << 1) + 1U;
            transpose_a_[static_cast<size_t>(i)] = dist(gen);
        }
    }

    int request(const unsigned char* data, int& matched_features, int block_size) {
        const auto feature_start = std::chrono::steady_clock::now();
        computeGearFeatures(data, block_size);
        const auto feature_end = std::chrono::steady_clock::now();
        produce_time_us_ += elapsedMicroseconds(feature_start, feature_end);

        candidate_counts_.clear();
        const auto index_start = std::chrono::steady_clock::now();

        const bool use_adaptive_search =
            (mode_ == IndexMode::Full || mode_ == IndexMode::NoBF || mode_ == IndexMode::NoIM);
        const bool use_monitor_eviction =
            (mode_ == IndexMode::Full || mode_ == IndexMode::NoBF);
        const bool use_position_eviction = (mode_ == IndexMode::Position);

        for (int i = 0; i < feature_num_; ++i) {
            const size_t idx = static_cast<size_t>(i);
            auto it_bucket = feature_tables_[idx].find(current_features_[idx]);
            if (it_bucket == feature_tables_[idx].end()) {
                continue;
            }

            std::vector<int>& bucket = it_bucket->second;
            size_t bucket_size = bucket.size();
            size_t search_size = bucket_size;

            if (use_adaptive_search) {
                search_size = std::min(bucket_size, search_limits_[idx]);
                if (search_size == search_limits_[idx]) {
                    search_limits_[idx]++;
                    if (search_size > monitor_threshold_) {
                        const size_t reduced = std::max<size_t>(1, search_size / 2);
                        search_limits_[idx] = reduced;

                        if (use_monitor_eviction && bucket_size > reduced) {
                            const auto erase_end =
                                std::next(bucket.begin(), static_cast<std::ptrdiff_t>(bucket_size - reduced));
                            bucket.erase(bucket.begin(), erase_end);
                            erase_count_++;
                            erased_entries_ += (bucket_size - bucket.size());
                            bucket_size = bucket.size();
                            search_size = std::min(bucket_size, search_size);
                        }
                    }
                }
            } else if (use_position_eviction) {
                const int min_block_id = static_cast<int>(current_block_id_ / 2);
                const auto erase_end = std::lower_bound(bucket.begin(), bucket.end(), min_block_id);
                if (erase_end != bucket.begin() && erase_end != bucket.end()) {
                    bucket.erase(bucket.begin(), erase_end);
                    erase_count_++;
                    erased_entries_ += (bucket_size - bucket.size());
                    bucket_size = bucket.size();
                    search_size = bucket_size;
                }
            }

            // Scan most recent entries first
            for (size_t j = 0; j < search_size; ++j) {
                const int candidate_id = bucket[bucket_size - j - 1];
                const int count = ++candidate_counts_[candidate_id];
                if (count == feature_num_) {
                    const auto index_end = std::chrono::steady_clock::now();
                    index_time_us_ += elapsedMicroseconds(index_start, index_end);
                    matched_features = feature_num_;
                    return candidate_id;
                }
            }
        }

        int best_reference = -1;
        int max_matches = 0;
        const int early_stop_matches = feature_num_ - 1;

        for (const auto& entry : candidate_counts_) {
            if (entry.second > max_matches) {
                max_matches = entry.second;
                best_reference = entry.first;
                if (max_matches == early_stop_matches) {
                    break;
                }
            }
        }

        const auto index_end = std::chrono::steady_clock::now();
        index_time_us_ += elapsedMicroseconds(index_start, index_end);
        matched_features = max_matches;
        return best_reference;
    }

    void insert(int block_id) {
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < feature_num_; ++i) {
            const size_t idx = static_cast<size_t>(i);
            feature_tables_[idx][current_features_[idx]].push_back(block_id);
        }
        insert_count_++;
        const auto end = std::chrono::steady_clock::now();
        insert_time_us_ += elapsedMicroseconds(start, end);
    }

    uint64_t calculateMemoryOverhead() {
        memory_overhead_bytes_ = 0;
        for (const auto& table : feature_tables_) {
            for (const auto& entry : table) {
                memory_overhead_bytes_ +=
                    sizeof(FeatureType) + sizeof(int) * entry.second.size();
            }
        }
        return memory_overhead_bytes_;
    }

    void printStats(std::ostream& os = std::cout) {
        calculateMemoryOverhead();
        const uint64_t mem_mb = memory_overhead_bytes_ / (1024ULL * 1024ULL);
        const uint64_t mem_kb = (memory_overhead_bytes_ % (1024ULL * 1024ULL)) / 1024ULL;
        const uint64_t mem_b = memory_overhead_bytes_ % 1024ULL;

        os << "Memory Overhead: " << mem_mb << "MB " << mem_kb << "KB " << mem_b << "B\n";
        os << "Calculate Fingerprint Time: " << formatDuration(produce_time_us_) << "\n";
        os << "Search Reference Block Time: " << formatDuration(index_time_us_) << "\n";
        os << "Insert Time: " << formatDuration(insert_time_us_) << "\n";
        os << "Index Erase Count: " << erase_count_
           << "\tErased Entries: " << erased_entries_ << "\n";

        if (mode_ == IndexMode::Full || mode_ == IndexMode::NoBF || mode_ == IndexMode::NoIM) {
            os << "Final Search Limits per Table:";
            for (int i = 0; i < feature_num_; ++i) {
                os << " [" << i << "]=" << search_limits_[static_cast<size_t>(i)];
            }
            os << "\n";
        }
    }

    void setCurrentBlockId(uint64_t block_id) noexcept { current_block_id_ = block_id; }
    uint64_t getFeatureTimeUs() const noexcept { return produce_time_us_; }
    uint64_t getSearchTimeUs() const noexcept { return index_time_us_; }
    uint64_t getInsertTimeUs() const noexcept { return insert_time_us_; }
    uint64_t getIndexingTimeUs() const noexcept { return index_time_us_ + insert_time_us_; }
    uint64_t getMemoryOverhead() const noexcept { return memory_overhead_bytes_; }
    uint64_t getInsertCount() const noexcept { return insert_count_; }
    uint64_t getEraseCount() const noexcept { return erase_count_; }
    uint64_t getErasedEntries() const noexcept { return erased_entries_; }
    int getWindowSize() const noexcept { return window_size_; }
    int getFeatureNum() const noexcept { return feature_num_; }
    IndexMode getMode() const noexcept { return mode_; }

private:
    void computeGearFeatures(const unsigned char* data, int block_size) {
        std::fill(current_features_.begin(), current_features_.end(),
                  std::numeric_limits<FeatureType>::max());

        rolling_hashes_.clear();
        if (block_size <= 0 || data == nullptr) {
            return;
        }
        const size_t expected_samples = static_cast<size_t>(block_size) / 16 + 1;
        if (rolling_hashes_.capacity() < expected_samples) {
            rolling_hashes_.reserve(expected_samples);
        }

        // Characterizing + Sampling (Odess 32-bit Gear rolling hash)
        uint32_t hash = 0;
        for (int i = 0; i < block_size; ++i) {
            hash = (hash >> 1) + G[data[i]];
            if ((hash & kDefaultGearMask) == 0U) {
                rolling_hashes_.push_back(hash);
            }
        }

        // Selecting: minimum affine-transformed hash per feature table
        for (int i = 0; i < feature_num_; ++i) {
            const size_t idx = static_cast<size_t>(i);
            const uint64_t m = transpose_m_[idx];
            const uint64_t a = transpose_a_[idx];
            FeatureType best = std::numeric_limits<FeatureType>::max();

            for (uint32_t sample : rolling_hashes_) {
                const FeatureType candidate =
                    static_cast<FeatureType>((m * static_cast<uint64_t>(sample) + a) & 0xFFFFFFFFULL);
                if (candidate < best) {
                    best = candidate;
                }
            }
            current_features_[idx] = best;
        }
    }

    IndexMode mode_;
    int window_size_;
    int feature_num_;
    size_t monitor_threshold_;

    std::vector<uint32_t> transpose_m_;
    std::vector<uint32_t> transpose_a_;
    std::vector<FeatureType> current_features_;
    std::vector<std::unordered_map<FeatureType, std::vector<int>>> feature_tables_;
    std::vector<size_t> search_limits_;

    // Reusable per-request scratch buffers to avoid repeated heap allocations
    std::vector<uint32_t> rolling_hashes_;
    std::unordered_map<int, int> candidate_counts_;

    uint64_t current_block_id_ = 0;
    uint64_t produce_time_us_ = 0;
    uint64_t index_time_us_ = 0;
    uint64_t insert_time_us_ = 0;
    uint64_t memory_overhead_bytes_ = 0;
    uint64_t erase_count_ = 0;
    uint64_t erased_entries_ = 0;
    uint64_t insert_count_ = 0;
};

using SimDelta = BeProIndex;

}  // namespace bepro
