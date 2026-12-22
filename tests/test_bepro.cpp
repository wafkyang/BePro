#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <vector>

#include "bePro/best_fit.h"
#include "bePro/pipeline.h"
#include "util/tools.h"
#include "util/xdelta3/xdelta3.h"

namespace fs = std::filesystem;

namespace {

std::vector<uint8_t> buildSyntheticDataset() {
    // Construct a deterministic dataset with:
    //  1) Unique pseudo-random base blocks (~8KB each)
    //  2) Exact duplicate copies (to verify deduplication)
    //  3) Slightly mutated copies (to verify similarity search & delta compression)
    //  4) High-entropy random chunks (to verify safe incompressible handling)
    std::mt19937 rng(20250210);
    std::uniform_int_distribution<int> byte_dist(0, 255);

    constexpr size_t kBaseCount = 16;
    constexpr size_t kChunkLen = 10 * 1024;
    std::vector<std::vector<uint8_t>> bases(kBaseCount, std::vector<uint8_t>(kChunkLen));

    for (size_t b = 0; b < kBaseCount; ++b) {
        for (size_t i = 0; i < kChunkLen; ++i) {
            bases[b][i] = static_cast<uint8_t>(byte_dist(rng));
        }
    }

    std::vector<uint8_t> data;
    data.reserve(kBaseCount * kChunkLen * 4);

    // Original bases
    for (const auto& base : bases) {
        data.insert(data.end(), base.begin(), base.end());
    }
    // Exact duplicates of first half
    for (size_t b = 0; b < kBaseCount / 2; ++b) {
        data.insert(data.end(), bases[b].begin(), bases[b].end());
    }
    // Near-duplicate mutated versions (modify 64 bytes per 10KB chunk -> >99% similar)
    for (size_t b = 0; b < kBaseCount; ++b) {
        std::vector<uint8_t> mutated = bases[b];
        for (size_t k = 0; k < 64; ++k) {
            const size_t pos = (b * 131 + k * 97) % mutated.size();
            mutated[pos] ^= static_cast<uint8_t>(0xA5U ^ (k & 0xFFU));
        }
        data.insert(data.end(), mutated.begin(), mutated.end());
    }
    // Extra incompressible random tail with non-aligned length
    const size_t tail_len = 54321;
    for (size_t i = 0; i < tail_len; ++i) {
        data.push_back(static_cast<uint8_t>(byte_dist(rng)));
    }
    // Add LZ4-compressible structured blocks so self-compression path is exercised
    for (size_t k = 0; k < 4; ++k) {
        for (size_t rep = 0; rep < 256; ++rep) {
            const std::string line =
                "BePro-compressible-log-entry-block-" + std::to_string(k) + "-0000000000\n";
            data.insert(data.end(), line.begin(), line.end());
        }
    }
    return data;
}

void writeBytes(const fs::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary);
    assert(out.is_open());
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    assert(out.good());
}

void testFastCDCIntegrity(const fs::path& file_path, size_t expected_size) {
    std::cout << "[TEST] FastCDC exact coverage & bounds across all 4 methods...\n";
    for (int method = ORIGIN_CDC; method <= NORMALIZED_2Bytes; ++method) {
        std::vector<uint64_t> offsets;
        const bool ok = fastcdc_chunking(offsets, file_path.c_str(), method);
        assert(ok);
        assert(offsets.size() >= 2);
        assert(offsets.front() == 0);
        assert(offsets.back() == expected_size);

        for (size_t i = 0; i + 1 < offsets.size(); ++i) {
            assert(offsets[i + 1] > offsets[i]);
            const uint64_t len = offsets[i + 1] - offsets[i];
            assert(len <= FASTCDC_MAX_SIZE);
        }
    }
}

void testXdelta3RoundTrip() {
    std::cout << "[TEST] xdelta3_compress_bounded encode/decode round-trip...\n";
    std::string src(8192, 'A');
    for (size_t i = 0; i < src.size(); ++i) {
        src[i] = static_cast<char>('A' + (i % 26));
    }
    std::string target = src;
    for (size_t i = 100; i < 164; ++i) {
        target[i] = 'Z';
    }

    std::vector<char> delta(target.size() * 2 + 4096);
    const int delta_len = xdelta3_compress_bounded(
        target.data(), static_cast<int>(target.size()),
        src.data(), static_cast<int>(src.size()),
        delta.data(), static_cast<int>(delta.size()), 1);
    assert(delta_len > 0);
    assert(static_cast<size_t>(delta_len) < target.size() / 4);

    std::vector<char> decoded(target.size() + 1024);
    const int dec_len = xdelta3_compress_bounded(
        delta.data(), delta_len,
        src.data(), static_cast<int>(src.size()),
        decoded.data(), static_cast<int>(decoded.size()), 0);
    assert(dec_len == static_cast<int>(target.size()));
    assert(std::string(decoded.data(), static_cast<size_t>(dec_len)) == target);

    // A source-only COPY needs no ADD/RUN bytes. Its empty data section
    // must have a valid zero-length range at the decoder boundary.
    const int copied = xdelta3_compress_bounded(
        src.data(), static_cast<int>(src.size()), src.data(), static_cast<int>(src.size()),
        delta.data(), static_cast<int>(delta.size()), 1);
    assert(copied > 0);
    const int restored = xdelta3_compress_bounded(
        delta.data(), copied, src.data(), static_cast<int>(src.size()),
        decoded.data(), static_cast<int>(decoded.size()), 0);
    assert(restored == static_cast<int>(src.size()));
    assert(std::string(decoded.data(), static_cast<size_t>(restored)) == src);

    // Bounded overflow protection check
    std::vector<char> tiny(4);
    const int overflow_ret = xdelta3_compress_bounded(
        target.data(), static_cast<int>(target.size()),
        src.data(), static_cast<int>(src.size()),
        tiny.data(), static_cast<int>(tiny.size()), 1);
    assert(overflow_ret == -1);
}

void testBeProAllModes(const fs::path& file_path, const fs::path& out_dir) {
    std::cout << "[TEST] BePro pipeline across all 5 index modes + fixed chunking...\n";
    const std::vector<bepro::IndexMode> modes = {
        bepro::IndexMode::Full,
        bepro::IndexMode::NoBF,
        bepro::IndexMode::NoILB,
        bepro::IndexMode::NoIM,
        bepro::IndexMode::Position
    };

    for (bepro::IndexMode mode : modes) {
        bepro::PipelineConfig cfg;
        cfg.input_file = file_path.string();
        cfg.window_size = 32;
        cfg.lower_threshold = 2;
        cfg.insert_threshold = 4;
        cfg.upper_threshold = 5;
        cfg.monitor_threshold = 16;  // Small threshold to exercise eviction paths
        cfg.mode = mode;
        cfg.chunking_mode = bepro::ChunkingMode::FastCDC;
        cfg.export_cdf = (mode == bepro::IndexMode::Full);
        cfg.export_results = (mode == bepro::IndexMode::Full);
        cfg.output_dir = out_dir.string();
        cfg.quiet = true;

        bepro::PipelineStats stats;
        const bool ok = bepro::runBeProPipeline(cfg, stats);
        assert(ok);
        assert(stats.file_size > 0);
        assert(stats.total_blocks > 0);
        assert(stats.final_size > 0);
        assert(stats.final_size < stats.file_size);
        assert(stats.dedup_count > 0);
        assert(stats.delta_count > 0);
        assert(stats.self_count > 0);
        assert(stats.self_reduce > 0);
        assert(stats.dedup_count + stats.delta_count + stats.self_count +
                   stats.uncompressed_count ==
               stats.total_blocks);
    }

    // Verify monitor-based eviction (Full) vs no eviction (NoIM) vs position eviction
    {
        std::mt19937 rng(777);
        std::uniform_int_distribution<int> byte_dist(0, 255);
        std::vector<uint8_t> base(8192);
        for (auto& b : base) {
            b = static_cast<uint8_t>(byte_dist(rng));
        }
        bepro::BeProIndex full_idx(32, 5, 2, bepro::IndexMode::Full);
        bepro::BeProIndex noim_idx(32, 5, 2, bepro::IndexMode::NoIM);
        bepro::BeProIndex pos_idx(32, 5, 2, bepro::IndexMode::Position);

        for (int blk = 0; blk < 20; ++blk) {
            std::vector<uint8_t> variant = base;
            // Small perturbation keeps several features colliding in the same buckets
            variant[static_cast<size_t>(blk * 17) % variant.size()] ^= static_cast<uint8_t>(blk + 1);

            int tag_full = 0, tag_noim = 0, tag_pos = 0;
            full_idx.setCurrentBlockId(static_cast<uint64_t>(blk));
            noim_idx.setCurrentBlockId(static_cast<uint64_t>(blk));
            pos_idx.setCurrentBlockId(static_cast<uint64_t>(blk));

            full_idx.request(variant.data(), tag_full, static_cast<int>(variant.size()));
            noim_idx.request(variant.data(), tag_noim, static_cast<int>(variant.size()));
            pos_idx.request(variant.data(), tag_pos, static_cast<int>(variant.size()));

            full_idx.insert(blk);
            noim_idx.insert(blk);
            pos_idx.insert(blk);
        }
        assert(full_idx.getEraseCount() > 0);
        assert(full_idx.getErasedEntries() > 0);
        assert(noim_idx.getEraseCount() == 0);
        assert(pos_idx.getEraseCount() > 0);
        assert(full_idx.calculateMemoryOverhead() < noim_idx.calculateMemoryOverhead());
    }

    // Verify File_OP sequential, random seek, and batch reading
    {
        File_OP fop(file_path.c_str(), 0, 4096);
        assert(fop.isOpen());
        assert(fop.getBlockNum() > 4);
        std::string b0(fop.getBlockFromSeek(0), 4096);
        std::string b2(fop.getBlockFromSeek(2), 4096);
        assert(fop.seekFile(0));
        assert(std::string(fop.nextBlock(), 4096) == b0);
        (void)fop.nextBlock();
        assert(std::string(fop.nextBlock(), 4096) == b2);

        File_OP batch_fop(file_path.c_str(), 3, 4096);
        assert(batch_fop.isOpen());
        char** batch = batch_fop.getBlocksFromSeek(0);
        assert(batch != nullptr);
        assert(std::string(batch[0], 4096) == b0);
        assert(std::string(batch[2], 4096) == b2);
    }

    // Fixed chunking test (including small non-aligned chunks)
    bepro::PipelineConfig fixed_cfg;
    fixed_cfg.input_file = file_path.string();
    fixed_cfg.window_size = 32;
    fixed_cfg.lower_threshold = 1;
    fixed_cfg.insert_threshold = 4;
    fixed_cfg.upper_threshold = 5;
    fixed_cfg.monitor_threshold = 64;
    fixed_cfg.chunking_mode = bepro::ChunkingMode::Fixed;
    fixed_cfg.fixed_block_size = 8192;
    fixed_cfg.quiet = true;

    bepro::PipelineStats fixed_stats;
    assert(bepro::runBeProPipeline(fixed_cfg, fixed_stats));
    assert(fixed_stats.final_size < fixed_stats.file_size);
    assert(fixed_stats.dedup_count + fixed_stats.delta_count + fixed_stats.self_count +
               fixed_stats.uncompressed_count ==
           fixed_stats.total_blocks);
}

void testSmallAndEdgeInputs(const fs::path& dir) {
    std::cout << "[TEST] Edge inputs (tiny file < W, Best-Fit empty bucket)...\n";
    const fs::path tiny_path = dir / "tiny.bin";
    writeBytes(tiny_path, {1, 2, 3, 4, 5, 6, 7, 8, 9, 10});

    bepro::PipelineConfig cfg;
    cfg.input_file = tiny_path.string();
    cfg.window_size = 32;
    cfg.lower_threshold = 1;
    cfg.insert_threshold = 4;
    cfg.upper_threshold = 5;
    cfg.monitor_threshold = 16;
    cfg.quiet = true;

    bepro::PipelineStats stats;
    assert(bepro::runBeProPipeline(cfg, stats));
    assert(stats.total_blocks == 1);
    assert(stats.file_size == 10);

    // BruteSimDelta with empty index & block smaller than W
    bepro::BruteSimDelta brute(32, 5);
    const std::vector<unsigned char> tiny_bytes = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    int tag = -1;
    auto cands = brute.request(tiny_bytes.data(), tag, static_cast<int>(tiny_bytes.size()));
    assert(cands.empty());
    assert(tag == 0);
    brute.insert(0);
    cands = brute.request(tiny_bytes.data(), tag, static_cast<int>(tiny_bytes.size()));
    assert(cands.size() == 1 && cands[0] == 0);
    assert(tag == 5);
}

void testCliExecutables(const fs::path& bin_dir,
                        const fs::path& dataset_path,
                        const fs::path& out_dir) {
    std::cout << "[TEST] CLI end-to-end execution (bepro, bestfit, fastcdc64)...\n";
    const std::string bepro_cmd =
        "\"" + (bin_dir / "bepro").string() + "\" \"" + dataset_path.string() +
        "\" 32 2 4 5 64 --mode full --cdf --save-results --output-dir \"" +
        out_dir.string() + "\" --quiet";
    assert(std::system(bepro_cmd.c_str()) == 0);

    const std::string bestfit_cmd =
        "\"" + (bin_dir / "bestfit").string() + "\" \"" + dataset_path.string() +
        "\" 32 5 --threads 4 --save-blocks --output-dir \"" +
        out_dir.string() + "\" --quiet";
    assert(std::system(bestfit_cmd.c_str()) == 0);

    const std::string fastcdc_cmd =
        "\"" + (bin_dir / "fastcdc64").string() + "\" \"" + dataset_path.string() + "\" 3";
    assert(std::system(fastcdc_cmd.c_str()) == 0);
}

}  // namespace

int main(int argc, char* argv[]) {
    const fs::path bin_dir = (argc >= 2) ? fs::path(argv[1]) : fs::path("build");
    const fs::path tmp_dir = fs::temp_directory_path() / "bepro_unit_tests";
    fs::remove_all(tmp_dir);
    fs::create_directories(tmp_dir);

    const fs::path dataset_path = tmp_dir / "synthetic.bin";
    const std::vector<uint8_t> dataset = buildSyntheticDataset();
    writeBytes(dataset_path, dataset);

    testFastCDCIntegrity(dataset_path, dataset.size());
    testXdelta3RoundTrip();
    testBeProAllModes(dataset_path, tmp_dir);
    testSmallAndEdgeInputs(tmp_dir);
    testCliExecutables(bin_dir, dataset_path, tmp_dir);

    fs::remove_all(tmp_dir);
    std::cout << "\nALL TESTS PASSED!\n";
    return 0;
}
