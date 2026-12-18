#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "bePro/best_fit.h"
#include "bePro/pipeline.h"
#include "util/lz4.h"
#include "util/tools.h"
#include "util/xdelta3/xdelta3.h"
#include "util/xxhash.h"

namespace {

struct WorkerStats {
    uint64_t final_size = 0;
    uint64_t delta_reduce = 0;
    uint64_t delta_size = 0;
    uint64_t delta_count = 0;
    uint64_t self_reduce = 0;
    uint64_t self_size = 0;
    uint64_t self_count = 0;
    uint64_t uncompressed_count = 0;
    uint64_t delta_time_us = 0;
    uint64_t self_time_us = 0;
    bool io_error = false;
};

void printUsage(const char* prog) {
    std::cerr
        << "Usage:\n"
        << "  " << prog << " <input_file> <window_size> <feature_num> [options]\n\n"
        << "Options:\n"
        << "  --threads <N>          Number of worker threads (default: hardware concurrency)\n"
        << "  --chunking <type>      Chunking mode: fastcdc (default), fixed\n"
        << "  --cdc-method <1..4>    FastCDC algorithm (default: 3 = normalized)\n"
        << "  --block-size <bytes>   Block size for fixed chunking (default: 8192)\n"
        << "  --save-blocks          Export best-fit per-block CSV file\n"
        << "  --output-dir <dir>     Directory for exported CSV file (default: .)\n"
        << "  -q, --quiet            Suppress progress output\n"
        << "  -h, --help             Show this help message\n";
}

bool parseInt(const char* text, int& out_val) {
    if (text == nullptr || *text == '\0') {
        return false;
    }
    char* end = nullptr;
    const long val = std::strtol(text, &end, 10);
    if (end == text || *end != '\0') {
        return false;
    }
    out_val = static_cast<int>(val);
    return true;
}

void runCompressionWorker(
    const std::string& input_file,
    int thread_id,
    int num_threads,
    size_t max_chunk_size,
    const std::vector<std::pair<int, std::vector<int>>>& request_results,
    const std::vector<uint64_t>& chunks_offset,
    bool write_csv,
    std::ofstream* csv_out,
    std::mutex* csv_mtx,
    WorkerStats& out_stats) {
    bepro::UniqueFile aux_file = bepro::openFileReadBinary(input_file.c_str());
    if (!aux_file) {
        out_stats.io_error = true;
        return;
    }

    const int lz4_bound = LZ4_compressBound(static_cast<int>(max_chunk_size));
    const size_t lz4_buf_size =
        static_cast<size_t>(std::max<int>(lz4_bound, 2 * static_cast<int>(max_chunk_size)));
    const size_t delta_buf_size = max_chunk_size * 2 + 4096;

    std::vector<char> current_block(max_chunk_size);
    std::vector<char> aux_block(max_chunk_size);
    std::vector<char> compressed(lz4_buf_size);
    std::vector<char> delta_compressed(delta_buf_size);

    constexpr int kInfSize = std::numeric_limits<int>::max();
    const size_t total_items = request_results.size();

    for (size_t i = static_cast<size_t>(thread_id); i < total_items;
         i += static_cast<size_t>(num_threads)) {
        const int block_id = request_results[i].first;
        const auto& candidates = request_results[i].second;

        const size_t block_size = static_cast<size_t>(
            chunks_offset[static_cast<size_t>(block_id) + 1] -
            chunks_offset[static_cast<size_t>(block_id)]);

        if (!bepro::seekFileOffset(aux_file.get(), chunks_offset[static_cast<size_t>(block_id)]) ||
            std::fread(current_block.data(), 1, block_size, aux_file.get()) != block_size) {
            out_stats.io_error = true;
            return;
        }

        // LZ4 self-compression
        const auto self_start = std::chrono::steady_clock::now();
        const int lz4_ret = LZ4_compress_default(
            current_block.data(), compressed.data(),
            static_cast<int>(block_size), static_cast<int>(compressed.size()));
        const auto self_end = std::chrono::steady_clock::now();
        const uint64_t self_us = bepro::elapsedMicroseconds(self_start, self_end);
        const int comp_self = (lz4_ret > 0) ? lz4_ret : kInfSize;

        // Evaluate all top-matched candidates to find best-fit reference block
        int best_delta_size = kInfSize;
        int best_ref_id = -1;
        uint64_t delta_us = 0;

        for (int candidate_id : candidates) {
            const size_t aux_size = static_cast<size_t>(
                chunks_offset[static_cast<size_t>(candidate_id) + 1] -
                chunks_offset[static_cast<size_t>(candidate_id)]);
            if (!bepro::seekFileOffset(aux_file.get(),
                                       chunks_offset[static_cast<size_t>(candidate_id)]) ||
                std::fread(aux_block.data(), 1, aux_size, aux_file.get()) != aux_size) {
                out_stats.io_error = true;
                return;
            }

            const auto d_start = std::chrono::steady_clock::now();
            const int xd3_ret = xdelta3_compress_bounded(
                current_block.data(), static_cast<int>(block_size),
                aux_block.data(), static_cast<int>(aux_size),
                delta_compressed.data(), static_cast<int>(delta_compressed.size()), 1);
            const auto d_end = std::chrono::steady_clock::now();
            delta_us += bepro::elapsedMicroseconds(d_start, d_end);

            if (xd3_ret > 0 && xd3_ret < best_delta_size) {
                best_delta_size = xd3_ret;
                best_ref_id = candidate_id;
            }
        }

        const int raw_size = static_cast<int>(block_size);
        const int best_non_delta = std::min(comp_self, raw_size);

        int op_type = -1;
        int chosen_ref = block_id;
        int final_block_size = raw_size;

        if (best_delta_size < best_non_delta) {
            op_type = 1;
            chosen_ref = best_ref_id;
            final_block_size = best_delta_size;
            out_stats.final_size += static_cast<uint64_t>(best_delta_size);
            out_stats.delta_reduce += static_cast<uint64_t>(raw_size - best_delta_size);
            out_stats.delta_size += block_size;
            out_stats.delta_count++;
            out_stats.delta_time_us += delta_us;
        } else if (comp_self < raw_size) {
            op_type = -1;
            chosen_ref = block_id;
            final_block_size = comp_self;
            out_stats.final_size += static_cast<uint64_t>(comp_self);
            out_stats.self_reduce += static_cast<uint64_t>(raw_size - comp_self);
            out_stats.self_size += block_size;
            out_stats.self_count++;
            out_stats.self_time_us += self_us;
        } else {
            op_type = -1;
            chosen_ref = block_id;
            final_block_size = raw_size;
            out_stats.final_size += block_size;
            out_stats.uncompressed_count++;
        }

        if (write_csv && csv_out != nullptr && csv_mtx != nullptr) {
            std::lock_guard<std::mutex> lock(*csv_mtx);
            (*csv_out) << block_id << "," << op_type << "," << chosen_ref << ","
                       << block_size << "," << final_block_size << "\n";
        }
    }
}

}  // namespace

int main(int argc, char* argv[]) {
    int num_threads = static_cast<int>(std::thread::hardware_concurrency());
    if (num_threads <= 0) {
        num_threads = 4;
    }

    bepro::ChunkingMode chunking_mode = bepro::ChunkingMode::FastCDC;
    int fastcdc_method = NORMALIZED_CDC;
    size_t fixed_block_size = BLOCK_SIZE;
    bool save_blocks = false;
    std::string output_dir = ".";
    bool quiet = false;
    std::vector<std::string> positional;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            printUsage(argv[0]);
            return 0;
        } else if (arg == "--threads") {
            if (i + 1 >= argc || !parseInt(argv[++i], num_threads) || num_threads <= 0) {
                std::cerr << "Error: --threads expects a positive integer\n";
                return 1;
            }
        } else if (arg == "--chunking") {
            if (i + 1 >= argc) {
                std::cerr << "Error: Missing --chunking value\n";
                return 1;
            }
            const std::string val = argv[++i];
            if (val == "fastcdc") {
                chunking_mode = bepro::ChunkingMode::FastCDC;
            } else if (val == "fixed") {
                chunking_mode = bepro::ChunkingMode::Fixed;
            } else {
                std::cerr << "Error: Unsupported chunking mode: " << val << "\n";
                return 1;
            }
        } else if (arg == "--cdc-method") {
            if (i + 1 >= argc || !parseInt(argv[++i], fastcdc_method) ||
                fastcdc_method < 1 || fastcdc_method > 4) {
                std::cerr << "Error: --cdc-method expects integer 1..4\n";
                return 1;
            }
        } else if (arg == "--block-size") {
            int sz = 0;
            if (i + 1 >= argc || !parseInt(argv[++i], sz) || sz <= 0) {
                std::cerr << "Error: --block-size expects a positive integer\n";
                return 1;
            }
            fixed_block_size = static_cast<size_t>(sz);
        } else if (arg == "--save-blocks") {
            save_blocks = true;
        } else if (arg == "--output-dir") {
            if (i + 1 >= argc) {
                std::cerr << "Error: Missing --output-dir value\n";
                return 1;
            }
            output_dir = argv[++i];
        } else if (arg == "-q" || arg == "--quiet") {
            quiet = true;
        } else if (!arg.empty() && arg[0] == '-') {
            std::cerr << "Error: Unknown option: " << arg << "\n";
            printUsage(argv[0]);
            return 1;
        } else {
            positional.push_back(arg);
        }
    }

    if (positional.size() != 3) {
        std::cerr << "Error: Expected 3 positional arguments, got " << positional.size() << "\n";
        printUsage(argv[0]);
        return 1;
    }

    const std::string filename = positional[0];
    int window_size = 0;
    int feature_num = 0;
    if (!parseInt(positional[1].c_str(), window_size) ||
        !parseInt(positional[2].c_str(), feature_num) ||
        window_size <= 0 || feature_num <= 0) {
        std::cerr << "Error: window_size and feature_num must be positive integers\n";
        return 1;
    }

    const std::string start_ts = bepro::getCurrentTimestamp();
    const std::string date_str = start_ts.substr(0, 10);
    const std::string base_name = bepro::extractBasename(filename);
    const std::string chunk_tag =
        (chunking_mode == bepro::ChunkingMode::FastCDC) ? "fastCDC" : "fixed";

    std::cout << "--------------------- Best-Fit (BruteSimDelta) ---------------------\n";
    std::cout << "Start time: " << start_ts << "\n";
    std::cout << "Input file: " << filename << "\n";
    std::cout << "Window size: " << window_size
              << " | Feature number: " << feature_num
              << " | Threads: " << num_threads
              << " | Chunking: " << chunk_tag << "\n";

    std::ofstream blocks_csv;
    std::mutex csv_mtx;
    if (save_blocks) {
        const std::string csv_path = bepro::joinPath(
            output_dir,
            "brute_" + base_name + "_" + chunk_tag + "_best_fit_blocks_" + date_str + ".csv");
        blocks_csv.open(csv_path, std::ios::out);
        if (!blocks_csv.is_open()) {
            std::cerr << "Error: Cannot open output CSV: " << csv_path << "\n";
            return 1;
        }
        std::cout << "Best-fit blocks CSV: " << csv_path << "\n";
        blocks_csv << "blockID,operate_type,ref_blockID,block_size,after_size\n";
    }

    const auto total_start = std::chrono::steady_clock::now();

    std::vector<uint64_t> chunks_offset;
    bool chunk_ok = false;
    if (chunking_mode == bepro::ChunkingMode::FastCDC) {
        chunk_ok = fastcdc_chunking(chunks_offset, filename.c_str(), fastcdc_method);
    } else {
        chunk_ok = bepro::fixed_chunking(chunks_offset, filename.c_str(), fixed_block_size);
    }
    if (!chunk_ok || chunks_offset.size() < 2) {
        std::cerr << "Error: Failed to chunk input file or file is empty\n";
        return 1;
    }

    const uint64_t num_blocks = static_cast<uint64_t>(chunks_offset.size() - 1);
    const uint64_t file_size = chunks_offset.back();

    size_t max_chunk_size = 0;
    for (uint64_t i = 0; i < num_blocks; ++i) {
        const size_t len = static_cast<size_t>(chunks_offset[i + 1] - chunks_offset[i]);
        if (len > max_chunk_size) {
            max_chunk_size = len;
        }
    }
    if (max_chunk_size == 0) {
        std::cerr << "Error: Maximum chunk size is zero\n";
        return 1;
    }

    bepro::UniqueFile seq_file = bepro::openFileReadBinary(filename.c_str());
    if (!seq_file) {
        std::cerr << "Error: Cannot open input file for reading: " << filename << "\n";
        return 1;
    }

    std::cout << "Number of blocks: " << num_blocks << "\n";

    std::unordered_map<XXH64_hash_t, int> dedup_map;
    dedup_map.reserve(static_cast<size_t>(std::min<uint64_t>(num_blocks, 1ULL << 20)));

    std::vector<std::pair<int, std::vector<int>>> request_results;
    request_results.reserve(static_cast<size_t>(num_blocks));

    bepro::BruteSimDelta index(window_size, feature_num);
    std::vector<char> block_buf(max_chunk_size);

    uint64_t read_time_us = 0;
    uint64_t dedup_time_us = 0;
    uint64_t request_time_us = 0;
    uint64_t dedup_count = 0;
    uint64_t dedup_reduce = 0;

    for (uint64_t i = 0; i < num_blocks; ++i) {
        const int block_id = static_cast<int>(i);
        const size_t block_size = static_cast<size_t>(chunks_offset[i + 1] - chunks_offset[i]);

        const auto read_start = std::chrono::steady_clock::now();
        const size_t nread = std::fread(block_buf.data(), 1, block_size, seq_file.get());
        const auto read_end = std::chrono::steady_clock::now();
        read_time_us += bepro::elapsedMicroseconds(read_start, read_end);

        if (nread != block_size) {
            std::cerr << "Error: Short read on block " << i << "\n";
            return 1;
        }

        const auto dedup_start = std::chrono::steady_clock::now();
        const XXH64_hash_t h = XXH64(block_buf.data(), block_size, 0);
        auto [it, inserted] = dedup_map.emplace(h, block_id);
        const auto dedup_end = std::chrono::steady_clock::now();
        dedup_time_us += bepro::elapsedMicroseconds(dedup_start, dedup_end);

        if (!inserted) {
            dedup_count++;
            dedup_reduce += block_size;
            if (save_blocks) {
                blocks_csv << block_id << ",0," << it->second << "," << block_size << ",0\n";
            }
            continue;
        }

        int matched_features = 0;
        const auto req_start = std::chrono::steady_clock::now();
        std::vector<int> candidates = index.request(
            reinterpret_cast<const unsigned char*>(block_buf.data()),
            matched_features,
            static_cast<int>(block_size));
        request_results.emplace_back(block_id, std::move(candidates));
        index.insert(block_id);
        const auto req_end = std::chrono::steady_clock::now();
        request_time_us += bepro::elapsedMicroseconds(req_start, req_end);

        if (!quiet && (i % 500 == 0)) {
            std::cerr << i << "/" << num_blocks << "\r" << std::flush;
        }
    }
    seq_file.reset();
    if (!quiet) {
        std::cerr << "\n";
    }

    // Parallel best-fit delta compression phase
    const int active_threads = std::max(
        1, std::min(num_threads, static_cast<int>(std::max<size_t>(1, request_results.size()))));
    std::cout << "Starting parallel best-fit compression with " << active_threads
              << " threads for " << request_results.size() << " unique blocks...\n";

    const auto comp_wall_start = std::chrono::steady_clock::now();
    std::vector<std::thread> threads;
    std::vector<WorkerStats> worker_stats(static_cast<size_t>(active_threads));
    threads.reserve(static_cast<size_t>(active_threads));

    for (int t = 0; t < active_threads; ++t) {
        threads.emplace_back(
            runCompressionWorker,
            std::cref(filename),
            t,
            active_threads,
            max_chunk_size,
            std::cref(request_results),
            std::cref(chunks_offset),
            save_blocks,
            save_blocks ? &blocks_csv : nullptr,
            save_blocks ? &csv_mtx : nullptr,
            std::ref(worker_stats[static_cast<size_t>(t)]));
    }
    for (auto& th : threads) {
        th.join();
    }
    const auto comp_wall_end = std::chrono::steady_clock::now();
    const uint64_t comp_wall_us = bepro::elapsedMicroseconds(comp_wall_start, comp_wall_end);

    WorkerStats agg;
    for (const auto& ws : worker_stats) {
        if (ws.io_error) {
            std::cerr << "Error: I/O failure occurred inside worker thread\n";
            return 1;
        }
        agg.final_size += ws.final_size;
        agg.delta_reduce += ws.delta_reduce;
        agg.delta_size += ws.delta_size;
        agg.delta_count += ws.delta_count;
        agg.self_reduce += ws.self_reduce;
        agg.self_size += ws.self_size;
        agg.self_count += ws.self_count;
        agg.uncompressed_count += ws.uncompressed_count;
        agg.delta_time_us += ws.delta_time_us;
        agg.self_time_us += ws.self_time_us;
    }

    const auto total_end = std::chrono::steady_clock::now();
    const uint64_t total_time_us = bepro::elapsedMicroseconds(total_start, total_end);

    const double size_ratio_pct =
        (file_size > 0) ? (static_cast<double>(agg.final_size) * 100.0 / static_cast<double>(file_size))
                        : 0.0;
    const double drr =
        (agg.final_size > 0) ? (static_cast<double>(file_size) / static_cast<double>(agg.final_size))
                             : 0.0;

    std::cout << "\n=== Summary (Best-Fit) ===\n";
    std::cout << "Total time(us): " << total_time_us << "us\n";
    std::cout << "Total time: " << bepro::formatDuration(total_time_us) << "\n";
    std::cout << "Compression wall time: " << bepro::formatDuration(comp_wall_us) << "\n";
    std::cout << "Number of blocks: " << num_blocks
              << "\tRequest time: " << bepro::formatDuration(request_time_us) << "\n";
    std::cout << "Read blocks time: " << bepro::formatDuration(read_time_us)
              << "\tDedup time: " << bepro::formatDuration(dedup_time_us) << "\n";
    std::cout << "Delta CPU time (sum): " << bepro::formatDuration(agg.delta_time_us)
              << "\tSelf CPU time (sum): " << bepro::formatDuration(agg.self_time_us) << "\n";

    std::cout << "Trace: " << filename << "\n";
    std::cout << "Method: Best-Fit (BruteSimDelta), W = " << window_size
              << ", feature_num = " << feature_num << "\n";
    std::cout << "Final size: " << agg.final_size << "/" << file_size << " ("
              << std::fixed << std::setprecision(2) << size_ratio_pct << "%) ("
              << drr << "x)\n";

    std::cout << "Dedup count: " << dedup_count
              << "\tDedup reduce: " << dedup_reduce << "\n";
    std::cout << "Delta count: " << agg.delta_count
              << "\tDelta size: " << agg.delta_size
              << "\tDelta reduce: " << agg.delta_reduce << "\n";
    std::cout << "Self count: " << agg.self_count
              << "\tSelf size: " << agg.self_size
              << "\tSelf reduce: " << agg.self_reduce << "\n";
    std::cout << "Uncompressed count: " << agg.uncompressed_count
              << "\tInsert SF count: " << index.getInsertCount() << "\n";

    index.printStats(std::cout);
    std::cout << "End time: " << bepro::getCurrentTimestamp() << "\n";

    return 0;
}
