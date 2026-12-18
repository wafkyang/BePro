#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <limits>
#include <random>
#include <unordered_map>
#include <vector>

#include "util/tools.h"

namespace bepro {

class BruteSimDelta {
public:
    static constexpr uint32_t kRabinBase = 37U;
    static constexpr uint32_t kRabinMod = 1000000007U;

    BruteSimDelta(int window_size, int feature_num)
        : window_size_(window_size),
          feature_num_(feature_num),
          transpose_m_(static_cast<size_t>(feature_num)),
          transpose_a_(static_cast<size_t>(feature_num)),
          current_features_(static_cast<size_t>(feature_num), 0),
          feature_tables_(static_cast<size_t>(feature_num)) {
        std::mt19937 gen(922);
        std::uniform_int_distribution<uint32_t> dist(
            std::numeric_limits<uint32_t>::min(),
            std::numeric_limits<uint32_t>::max());

        for (int i = 0; i < feature_num_; ++i) {
            transpose_m_[static_cast<size_t>(i)] = ((dist(gen) >> 1) << 1) + 1U;
            transpose_a_[static_cast<size_t>(i)] = dist(gen);
        }

        a_power_ = 1;
        for (int i = 0; i < window_size_ - 1; ++i) {
            a_power_ = (a_power_ * kRabinBase) % kRabinMod;
        }
    }

    const std::vector<uint32_t>& computeFeatures(const unsigned char* data, int block_size) {
        std::fill(current_features_.begin(), current_features_.end(), 0U);
        if (data == nullptr || block_size <= 0 || window_size_ <= 0) {
            return current_features_;
        }

        const int eff_w = std::min(window_size_, block_size);
        int64_t fp = 0;
        for (int m = 0; m < eff_w; ++m) {
            fp = (fp * kRabinBase + static_cast<uint64_t>(data[m])) % kRabinMod;
        }

        const int num_windows = block_size - eff_w + 1;
        for (int m = 0; m < num_windows; ++m) {
            const uint64_t ufp = static_cast<uint64_t>(fp);
            for (int i = 0; i < feature_num_; ++i) {
                const size_t idx = static_cast<size_t>(i);
                const uint32_t candidate = static_cast<uint32_t>(
                    (static_cast<uint64_t>(transpose_m_[idx]) * ufp + transpose_a_[idx]) & 0xFFFFFFFFULL);
                if (candidate >= current_features_[idx]) {
                    current_features_[idx] = candidate;
                }
            }

            if (m + 1 < num_windows) {
                const uint64_t out_term = (static_cast<uint64_t>(data[m]) * a_power_) % kRabinMod;
                fp -= static_cast<int64_t>(out_term);
                if (fp < 0) {
                    fp += kRabinMod;
                }
                fp = (fp * kRabinBase + static_cast<uint64_t>(data[m + eff_w])) % kRabinMod;
            }
        }
        return current_features_;
    }

    std::vector<int> request(const unsigned char* data, int& matched_features, int block_size) {
        const auto feat_start = std::chrono::steady_clock::now();
        computeFeatures(data, block_size);
        const auto feat_end = std::chrono::steady_clock::now();
        produce_time_us_ += elapsedMicroseconds(feat_start, feat_end);

        candidate_counts_.clear();
        const auto idx_start = std::chrono::steady_clock::now();

        for (int i = 0; i < feature_num_; ++i) {
            const size_t idx = static_cast<size_t>(i);
            const auto it = feature_tables_[idx].find(current_features_[idx]);
            if (it == feature_tables_[idx].end()) {
                continue;
            }
            for (int block_id : it->second) {
                candidate_counts_[block_id]++;
            }
        }

        std::vector<int> best_candidates;
        int max_matches = 0;
        for (const auto& entry : candidate_counts_) {
            if (entry.second > max_matches) {
                max_matches = entry.second;
                best_candidates.clear();
                best_candidates.push_back(entry.first);
            } else if (entry.second == max_matches) {
                best_candidates.push_back(entry.first);
            }
        }

        const auto idx_end = std::chrono::steady_clock::now();
        index_time_us_ += elapsedMicroseconds(idx_start, idx_end);
        matched_features = max_matches;
        return best_candidates;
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

    uint64_t calculateMemoryOverhead() const {
        uint64_t bytes = 0;
        for (const auto& table : feature_tables_) {
            for (const auto& entry : table) {
                bytes += sizeof(uint32_t) + sizeof(int) * entry.second.size();
            }
        }
        return bytes;
    }

    void printStats(std::ostream& os = std::cout) const {
        const uint64_t mem = calculateMemoryOverhead();
        const uint64_t mem_mb = mem / (1024ULL * 1024ULL);
        const uint64_t mem_kb = (mem % (1024ULL * 1024ULL)) / 1024ULL;
        const uint64_t mem_b = mem % 1024ULL;

        os << "Memory Overhead: " << mem_mb << "MB " << mem_kb << "KB " << mem_b << "B\n";
        os << "Calculate Fingerprint Time: " << formatDuration(produce_time_us_) << "\n";
        os << "Search Reference Block Time: " << formatDuration(index_time_us_) << "\n";
        os << "Insert Time: " << formatDuration(insert_time_us_) << "\n";
    }

    uint64_t getFeatureTimeUs() const noexcept { return produce_time_us_; }
    uint64_t getIndexTimeUs() const noexcept { return index_time_us_; }
    uint64_t getInsertTimeUs() const noexcept { return insert_time_us_; }
    uint64_t getInsertCount() const noexcept { return insert_count_; }

private:
    int window_size_;
    int feature_num_;
    uint64_t a_power_ = 1;

    std::vector<uint32_t> transpose_m_;
    std::vector<uint32_t> transpose_a_;
    std::vector<uint32_t> current_features_;
    std::vector<std::unordered_map<uint32_t, std::vector<int>>> feature_tables_;
    std::unordered_map<int, int> candidate_counts_;

    uint64_t produce_time_us_ = 0;
    uint64_t index_time_us_ = 0;
    uint64_t insert_time_us_ = 0;
    uint64_t insert_count_ = 0;
};

}  // namespace bepro
