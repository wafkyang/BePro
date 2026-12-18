#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "bePro/bepro_index.h"
#include "util/lz4.h"
#include "util/tools.h"
#include "util/xdelta3/xdelta3.h"
#include "util/xxhash.h"

namespace bepro {

enum class ChunkingMode {
    FastCDC,
    Fixed
};

struct PipelineConfig {
    std::string input_file;
    int window_size = 32;
    int lower_threshold = 2;
    int insert_threshold = 4;
    int upper_threshold = 5;
    int monitor_threshold = 1024;
    IndexMode mode = IndexMode::Full;
    ChunkingMode chunking_mode = ChunkingMode::FastCDC;
    int fastcdc_method = NORMALIZED_CDC;
    size_t fixed_block_size = BLOCK_SIZE;
    bool export_cdf = false;
    bool export_results = false;
    std::string output_dir = ".";
    bool quiet = false;
};

struct PipelineStats {
    uint64_t file_size = 0;
    uint64_t total_blocks = 0;
    uint64_t final_size = 0;

    uint64_t dedup_count = 0;
    uint64_t dedup_reduce = 0;
    uint64_t delta_count = 0;
    uint64_t delta_size = 0;
    uint64_t delta_reduce = 0;
    uint64_t self_count = 0;
    uint64_t self_size = 0;
    uint64_t self_reduce = 0;
    uint64_t uncompressed_count = 0;
    uint64_t insert_count = 0;

    uint64_t total_time_us = 0;
    uint64_t read_time_us = 0;
    uint64_t dedup_time_us = 0;
    uint64_t request_time_us = 0;
    uint64_t feature_time_us = 0;
    uint64_t indexing_time_us = 0;
    uint64_t delta_time_us = 0;
    uint64_t self_time_us = 0;
    uint64_t memory_overhead_bytes = 0;
};

inline std::string joinPath(const std::string& dir, const std::string& filename) {
    if (dir.empty() || dir == ".") {
        return filename;
    }
    if (dir.back() == '/' || dir.back() == '\\') {
        return dir + filename;
    }
    return dir + "/" + filename;
}

inline bool validateConfig(const PipelineConfig& cfg, std::string& err) {
    if (cfg.input_file.empty()) {
        err = "Input file path cannot be empty";
        return false;
    }
    if (cfg.window_size <= 0) {
        err = "window_size must be positive";
        return false;
    }
    if (cfg.upper_threshold <= 0) {
        err = "upperThreshold (feature count) must be positive";
        return false;
    }
    if (cfg.lower_threshold < 0 || cfg.insert_threshold < 0) {
        err = "lowerThreshold and insertThreshold must be non-negative";
        return false;
    }
    if (cfg.monitor_threshold <= 0) {
        err = "monitor threshold must be positive";
        return false;
    }
    if (cfg.chunking_mode == ChunkingMode::Fixed && cfg.fixed_block_size == 0) {
        err = "fixed block size must be positive";
        return false;
    }
    return true;
}

inline bool runBeProPipeline(const PipelineConfig& cfg, PipelineStats& stats) {
    std::string err;
    if (!validateConfig(cfg, err)) {
        std::cerr << "Error: " << err << std::endl;
        return false;
    }

    const std::string start_ts = getCurrentTimestamp();
    const std::string date_str = start_ts.substr(0, 10);
    const std::string base_name = extractBasename(cfg.input_file);
    const std::string mode_tag = toString(cfg.mode);
    const std::string chunk_tag =
        (cfg.chunking_mode == ChunkingMode::FastCDC) ? "fastCDC" : "fixed";

    std::cout << "--------------------- BePro (" << mode_tag << ") ---------------------" << std::endl;
    std::cout << "Start time: " << start_ts << std::endl;
    std::cout << "Input file: " << cfg.input_file << std::endl;
    std::cout << "Mode: " << mode_tag << " | Chunking: " << chunk_tag << std::endl;
    std::cout << "Window size: " << cfg.window_size
              << " | Lower: " << cfg.lower_threshold
              << " | Insert: " << cfg.insert_threshold
              << " | Upper: " << cfg.upper_threshold
              << " | Monitor: " << cfg.monitor_threshold << std::endl;

    std::ofstream cdf_file;
    std::string cdf_path;
    if (cfg.export_cdf) {
        cdf_path = joinPath(cfg.output_dir,
                            base_name + "_bePro_" + mode_tag + "_" + chunk_tag +
                                "_cdf_" + date_str + ".csv");
        cdf_file.open(cdf_path, std::ios::out);
        if (!cdf_file.is_open()) {
            std::cerr << "Error: Cannot open CDF output file: " << cdf_path << std::endl;
            return false;
        }
        std::cout << "CDF output: " << cdf_path << std::endl;
        cdf_file << "blockID,operate_type,ref_blockID,block_size,after_size\n";
    }

    const auto total_start = std::chrono::steady_clock::now();

    // 1. Chunking phase
    std::vector<uint64_t> chunks_offset;
    bool chunk_ok = false;
    if (cfg.chunking_mode == ChunkingMode::FastCDC) {
        chunk_ok = fastcdc_chunking(chunks_offset, cfg.input_file.c_str(), cfg.fastcdc_method);
    } else {
        chunk_ok = fixed_chunking(chunks_offset, cfg.input_file.c_str(), cfg.fixed_block_size);
    }
    if (!chunk_ok || chunks_offset.size() < 2) {
        std::cerr << "Error: Failed to chunk input file or file is empty" << std::endl;
        return false;
    }

    const uint64_t num_blocks = static_cast<uint64_t>(chunks_offset.size() - 1);
    const uint64_t file_size = chunks_offset.back();
    stats.total_blocks = num_blocks;
    stats.file_size = file_size;

    size_t max_chunk_size = 0;
    for (size_t i = 0; i < num_blocks; ++i) {
        const size_t len = static_cast<size_t>(chunks_offset[i + 1] - chunks_offset[i]);
        if (len > max_chunk_size) {
            max_chunk_size = len;
        }
    }
    if (max_chunk_size == 0) {
        std::cerr << "Error: Maximum chunk size is zero" << std::endl;
        return false;
    }

    UniqueFile seq_file = openFileReadBinary(cfg.input_file.c_str());
    UniqueFile aux_file = openFileReadBinary(cfg.input_file.c_str());
    if (!seq_file || !aux_file) {
        std::cerr << "Error: Cannot open input file for reading: " << cfg.input_file << std::endl;
        return false;
    }

    std::cout << "Number of blocks: " << num_blocks << " (max chunk: " << max_chunk_size
              << " bytes)" << std::endl;

    std::unordered_map<XXH64_hash_t, int> dedup_map;
    dedup_map.reserve(static_cast<size_t>(std::min<uint64_t>(num_blocks, 1ULL << 20)));

    std::vector<std::pair<int, int>> request_results;
    request_results.reserve(static_cast<size_t>(num_blocks));

    BeProIndex index(cfg.window_size, cfg.upper_threshold, cfg.monitor_threshold, cfg.mode);

    std::vector<char> block_buf(max_chunk_size);
    std::vector<char> aux_buf(max_chunk_size);

    // 2. Deduplication + Similarity Indexing phase
    for (uint64_t i = 0; i < num_blocks; ++i) {
        const int block_id = static_cast<int>(i);
        const size_t block_size = static_cast<size_t>(chunks_offset[i + 1] - chunks_offset[i]);

        const auto read_start = std::chrono::steady_clock::now();
        const size_t nread = std::fread(block_buf.data(), 1, block_size, seq_file.get());
        const auto read_end = std::chrono::steady_clock::now();
        stats.read_time_us += elapsedMicroseconds(read_start, read_end);

        if (nread != block_size) {
            std::cerr << "Error: Short read on block " << i << " (expected " << block_size
                      << ", got " << nread << ")" << std::endl;
            return false;
        }

        // Exact deduplication
        const auto dedup_start = std::chrono::steady_clock::now();
        const XXH64_hash_t h = XXH64(block_buf.data(), block_size, 0);
        auto [it, inserted] = dedup_map.emplace(h, block_id);
        const auto dedup_end = std::chrono::steady_clock::now();
        stats.dedup_time_us += elapsedMicroseconds(dedup_start, dedup_end);

        if (!inserted) {
            stats.dedup_count++;
            stats.dedup_reduce += block_size;
            if (cfg.export_cdf) {
                cdf_file << block_id << ",0," << it->second << "," << block_size << ",0\n";
            }
            continue;
        }

        // Similarity search & index update
        index.setCurrentBlockId(i);
        int matched_features = 0;

        const auto req_start = std::chrono::steady_clock::now();
        const int ref_id = index.request(
            reinterpret_cast<const unsigned char*>(block_buf.data()),
            matched_features,
            static_cast<int>(block_size));

        const bool accept_candidate =
            (cfg.mode == IndexMode::NoBF) ? (ref_id != -1)
                                          : (ref_id != -1 && matched_features >= cfg.lower_threshold);
        request_results.emplace_back(block_id, accept_candidate ? ref_id : -1);

        const bool should_insert =
            (cfg.mode == IndexMode::NoIM) ? true : (matched_features <= cfg.insert_threshold);
        if (should_insert) {
            index.insert(block_id);
        }
        const auto req_end = std::chrono::steady_clock::now();
        stats.request_time_us += elapsedMicroseconds(req_start, req_end);

        if (!cfg.quiet && (i % 5000 == 0)) {
            std::cerr << i << "/" << num_blocks << "\r" << std::flush;
        }
    }
    seq_file.reset();
    if (!cfg.quiet) {
        std::cerr << "\n";
    }

    // 3. Compression phase (LZ4 self-compression vs xdelta3 delta compression)
    std::cout << "Starting compression for " << request_results.size() << " unique blocks..."
              << std::endl;

    const int lz4_bound = LZ4_compressBound(static_cast<int>(max_chunk_size));
    const size_t lz4_buf_size = static_cast<size_t>(std::max<int>(lz4_bound, 2 * static_cast<int>(max_chunk_size)));
    const size_t delta_buf_size = max_chunk_size * 2 + 4096;
    std::vector<char> lz4_out(lz4_buf_size);
    std::vector<char> delta_out(delta_buf_size);

    constexpr int kInfSize = std::numeric_limits<int>::max();
    size_t comp_idx = 0;
    const size_t total_comp = request_results.size();

    for (const auto& [block_id, ref_id] : request_results) {
        const size_t block_size =
            static_cast<size_t>(chunks_offset[static_cast<size_t>(block_id) + 1] -
                                chunks_offset[static_cast<size_t>(block_id)]);
        size_t aux_size = 0;

        if (ref_id != -1) {
            aux_size = static_cast<size_t>(chunks_offset[static_cast<size_t>(ref_id) + 1] -
                                           chunks_offset[static_cast<size_t>(ref_id)]);
            if (!seekFileOffset(aux_file.get(), chunks_offset[static_cast<size_t>(ref_id)]) ||
                std::fread(aux_buf.data(), 1, aux_size, aux_file.get()) != aux_size) {
                std::cerr << "Error: Failed to read reference block " << ref_id << std::endl;
                return false;
            }
        }

        if (!seekFileOffset(aux_file.get(), chunks_offset[static_cast<size_t>(block_id)]) ||
            std::fread(block_buf.data(), 1, block_size, aux_file.get()) != block_size) {
            std::cerr << "Error: Failed to read target block " << block_id << std::endl;
            return false;
        }

        // Self compression via LZ4
        const auto self_start = std::chrono::steady_clock::now();
        const int lz4_ret = LZ4_compress_default(
            block_buf.data(), lz4_out.data(),
            static_cast<int>(block_size), static_cast<int>(lz4_out.size()));
        const auto self_end = std::chrono::steady_clock::now();
        const uint64_t self_us = elapsedMicroseconds(self_start, self_end);
        const int comp_self = (lz4_ret > 0) ? lz4_ret : kInfSize;

        // Delta compression via xdelta3
        int comp_delta = kInfSize;
        uint64_t delta_us = 0;
        if (ref_id != -1) {
            const auto delta_start = std::chrono::steady_clock::now();
            const int xd3_ret = xdelta3_compress_bounded(
                block_buf.data(), static_cast<int>(block_size),
                aux_buf.data(), static_cast<int>(aux_size),
                delta_out.data(), static_cast<int>(delta_out.size()), 1);
            const auto delta_end = std::chrono::steady_clock::now();
            delta_us = elapsedMicroseconds(delta_start, delta_end);
            if (xd3_ret > 0) {
                comp_delta = xd3_ret;
            }
        }

        // Pick smallest representation among delta, self-compressed, and raw block
        const int raw_size = static_cast<int>(block_size);
        const int best_non_delta = std::min(comp_self, raw_size);

        if (comp_delta < best_non_delta) {
            stats.final_size += static_cast<uint64_t>(comp_delta);
            stats.delta_time_us += delta_us;
            stats.delta_reduce += static_cast<uint64_t>(raw_size - comp_delta);
            stats.delta_size += block_size;
            stats.delta_count++;
            if (cfg.export_cdf) {
                cdf_file << block_id << ",1," << ref_id << "," << block_size << ","
                         << comp_delta << "\n";
            }
        } else if (comp_self < raw_size) {
            stats.final_size += static_cast<uint64_t>(comp_self);
            stats.self_time_us += self_us;
            stats.self_reduce += static_cast<uint64_t>(raw_size - comp_self);
            stats.self_size += block_size;
            stats.self_count++;
            if (cfg.export_cdf) {
                cdf_file << block_id << ",-1," << block_id << "," << block_size << ","
                         << comp_self << "\n";
            }
        } else {
            stats.final_size += block_size;
            stats.uncompressed_count++;
            if (cfg.export_cdf) {
                cdf_file << block_id << ",-1," << block_id << "," << block_size << ","
                         << block_size << "\n";
            }
        }

        if (!cfg.quiet && (comp_idx++ % 5000 == 0)) {
            std::cerr << comp_idx << "/" << total_comp << "\r" << std::flush;
        }
    }
    aux_file.reset();
    if (!cfg.quiet) {
        std::cerr << "\n";
    }

    const auto total_end = std::chrono::steady_clock::now();
    stats.total_time_us = elapsedMicroseconds(total_start, total_end);
    stats.insert_count = index.getInsertCount();
    stats.feature_time_us = index.getFeatureTimeUs();
    stats.indexing_time_us = index.getIndexingTimeUs();
    stats.memory_overhead_bytes = index.calculateMemoryOverhead();

    // 4. Print summary metrics
    const double size_ratio_pct =
        (file_size > 0) ? (static_cast<double>(stats.final_size) * 100.0 / static_cast<double>(file_size))
                        : 0.0;
    const double drr =
        (stats.final_size > 0) ? (static_cast<double>(file_size) / static_cast<double>(stats.final_size))
                               : 0.0;
    const double dce =
        (stats.delta_count > 0)
            ? (static_cast<double>(stats.delta_reduce) / static_cast<double>(stats.delta_count))
            : 0.0;
    const uint64_t non_dedup_blocks =
        (num_blocks >= stats.dedup_count) ? (num_blocks - stats.dedup_count) : 0;

    std::cout << "\n=== Summary (" << mode_tag << ") ===\n";
    std::cout << "Total time(us): " << stats.total_time_us << "us\n";
    std::cout << "Total time: " << formatDuration(stats.total_time_us) << "\n";
    std::cout << "Number of blocks: " << num_blocks
              << "\tRequest time: " << formatDuration(stats.request_time_us) << "\n";
    std::cout << "Read blocks time: " << formatDuration(stats.read_time_us) << "\n";
    std::cout << "Dedup time: " << formatDuration(stats.dedup_time_us) << "\n";
    std::cout << "Delta time: " << formatDuration(stats.delta_time_us)
              << "\tSelf time: " << formatDuration(stats.self_time_us) << "\n";

    std::cout << "Trace: " << cfg.input_file << "\n";
    std::cout << "Method: BePro(" << mode_tag << "), W = " << cfg.window_size
              << ", lowerThreshold = " << cfg.lower_threshold
              << ", insertThreshold = " << cfg.insert_threshold
              << ", upperThreshold = " << cfg.upper_threshold
              << ", monitor = " << cfg.monitor_threshold << "\n";

    std::cout << "Final size: " << stats.final_size << "/" << file_size << " ("
              << std::fixed << std::setprecision(2) << size_ratio_pct << "%) ("
              << drr << "x)\n";

    std::cout << "Dedup count: " << stats.dedup_count
              << "\tDedup reduce: " << stats.dedup_reduce << "\n";
    std::cout << "Delta count: " << stats.delta_count
              << "\tDelta size: " << stats.delta_size
              << "\tDelta reduce: " << stats.delta_reduce << "\n";
    std::cout << "Self count: " << stats.self_count
              << "\tSelf size: " << stats.self_size
              << "\tSelf reduce: " << stats.self_reduce << "\n";
    std::cout << "Uncompressed count: " << stats.uncompressed_count
              << "\tInsert SF count: " << stats.insert_count << "\n";

    index.printStats(std::cout);

    if (non_dedup_blocks > 0) {
        const double src =
            static_cast<double>(stats.delta_count) / static_cast<double>(non_dedup_blocks);
        const double aft =
            static_cast<double>(stats.feature_time_us) / static_cast<double>(non_dedup_blocks);
        const double ait =
            static_cast<double>(stats.indexing_time_us) / static_cast<double>(non_dedup_blocks);
        const double adt =
            (stats.delta_count > 0)
                ? (static_cast<double>(stats.delta_time_us) / static_cast<double>(stats.delta_count))
                : 0.0;

        std::cout << std::fixed << std::setprecision(4);
        std::cout << "DRR: " << drr << "\tDCE: " << dce << "\tSRC: " << src << "\n";
        std::cout << "AFT: " << aft << " us/blk\tAIT: " << ait << " us/blk\tADT: "
                  << adt << " us/blk\n";
    }

    const uint64_t total_processing_us =
        stats.feature_time_us + stats.indexing_time_us + stats.delta_time_us +
        stats.read_time_us + stats.dedup_time_us;
    if (total_processing_us > 0 && file_size > 0) {
        const double fme =
            static_cast<double>(stats.memory_overhead_bytes) / static_cast<double>(file_size);
        const double throughput_mb_s =
            static_cast<double>(file_size) / static_cast<double>(total_processing_us);
        std::cout << std::fixed << std::setprecision(6);
        std::cout << "FME: " << fme << "\tThroughput: " << std::setprecision(2)
                  << throughput_mb_s << " MB/s\n";
    }

    // 5. Optional request-results CSV export
    if (cfg.export_results) {
        const std::string result_path =
            joinPath(cfg.output_dir,
                     base_name + "_bePro_" + mode_tag + "_" + chunk_tag +
                         "_result_" + date_str + ".csv");
        std::ofstream result_file(result_path, std::ios::out);
        if (!result_file.is_open()) {
            std::cerr << "Error: Cannot open result file for writing: " << result_path << std::endl;
            return false;
        }
        result_file << "blockID,block_size,ref_blockID,ref_block_size\n";
        for (const auto& [block_id, ref_id] : request_results) {
            const uint64_t blk_sz =
                chunks_offset[static_cast<size_t>(block_id) + 1] -
                chunks_offset[static_cast<size_t>(block_id)];
            const uint64_t ref_sz =
                (ref_id != -1)
                    ? (chunks_offset[static_cast<size_t>(ref_id) + 1] -
                       chunks_offset[static_cast<size_t>(ref_id)])
                    : 0;
            result_file << block_id << "," << blk_sz << "," << ref_id << "," << ref_sz << "\n";
        }
        std::cout << "Request results saved to: " << result_path << std::endl;
    }

    std::cout << "End time: " << getCurrentTimestamp() << std::endl;
    return true;
}

}  // namespace bepro
