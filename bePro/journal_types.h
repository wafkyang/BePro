#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace journal {
using Id = uint64_t;
constexpr Id no_id = UINT64_MAX;
using Features = std::vector<uint32_t>;
struct Config {
    std::string scheme = "bepro-j", extractor = "gear", trace_csv;
    std::string refresh_mode = "amortized";
    std::string odess_direction = "max";
    size_t argus_bins = 12;
    size_t features = 12, window_size = 32, max_chain_depth = 1;
    size_t lower = 2, insert_threshold = 4, monitor = 1024, sf_count = 3, sf_width = 4;
    size_t bucket_cap = 4096, memory_budget_mb = 0;
    size_t budget = 512, budget_min = 32, budget_max = 8192, window = 100;
    size_t warm = 8, probe_period = 32, metadata = 8, sample_stride = 1, top_k = 5;
    size_t threads = 1, oracle_max_candidates = 0;
    size_t cal_period = 16;
    size_t refresh_warm = 8, refresh_period = 32;
    double refresh_beta = 1.25;
    double lz4_alpha = 0.1, refresh_margin = 0.30;
    double fallback_ratio = 0.5, tau = 0.02, alpha = 0.2;
    double rho_low = 0.1, rho_high = 0.3, eta_expand = 0.05;
    bool rare_first = true, im = true, adaptive_gf = true, budget_ctrl = true;
    bool verify = false, exact = false, prune = true;
    bool manifest = false;
    size_t max_files = 0;
};
struct Match {
    Id id = no_id;
    size_t k = 0, rank = 0, checks = 0, pruned = 0;
    size_t tier = 0;
};
struct IndexStats {
    uint64_t inserted = 0, skipped = 0, evicted = 0, logical = 0, estimated = 0;
    size_t cap = 0;
};
}  // namespace journal
