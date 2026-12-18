#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "bePro/pipeline.h"

namespace {

void printUsage(const char* prog) {
    std::cerr
        << "Usage:\n"
        << "  " << prog
        << " <input_file> <window_size> <lowerThreshold> <insertThreshold> <upperThreshold> <monitor> [options]\n\n"
        << "Options:\n"
        << "  --mode <mode>          BePro variant: full (default), no-bf, no-ilb, no-im, position\n"
        << "  --chunking <type>      Chunking mode: fastcdc (default), fixed\n"
        << "  --cdc-method <1..4>    FastCDC algorithm (default: 3 = normalized)\n"
        << "  --block-size <bytes>   Block size for fixed chunking (default: 8192)\n"
        << "  --cdf                  Export per-block CDF CSV file\n"
        << "  --save-results         Export candidate reference pairs CSV file\n"
        << "  --output-dir <dir>     Directory for exported CSV files (default: .)\n"
        << "  -q, --quiet            Suppress progress indicator output\n"
        << "  -h, --help             Show this help message\n\n"
        << "Example:\n"
        << "  " << prog << " /path/to/dataset 32 2 4 5 1024 --mode full --cdf\n";
}

bool parsePositiveInt(const char* text, int& out_val) {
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

}  // namespace

int main(int argc, char* argv[]) {
    bepro::PipelineConfig cfg;
    std::vector<std::string> positional;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            printUsage(argv[0]);
            return 0;
        } else if (arg == "--mode") {
            if (i + 1 >= argc || !bepro::parseIndexMode(argv[++i], cfg.mode)) {
                std::cerr << "Error: Invalid or missing --mode value\n";
                printUsage(argv[0]);
                return 1;
            }
        } else if (arg == "--chunking") {
            if (i + 1 >= argc) {
                std::cerr << "Error: Missing --chunking value\n";
                return 1;
            }
            const std::string val = argv[++i];
            if (val == "fastcdc") {
                cfg.chunking_mode = bepro::ChunkingMode::FastCDC;
            } else if (val == "fixed") {
                cfg.chunking_mode = bepro::ChunkingMode::Fixed;
            } else {
                std::cerr << "Error: Unsupported chunking mode: " << val << "\n";
                return 1;
            }
        } else if (arg == "--cdc-method") {
            if (i + 1 >= argc || !parsePositiveInt(argv[++i], cfg.fastcdc_method) ||
                cfg.fastcdc_method < 1 || cfg.fastcdc_method > 4) {
                std::cerr << "Error: --cdc-method expects integer 1..4\n";
                return 1;
            }
        } else if (arg == "--block-size") {
            int sz = 0;
            if (i + 1 >= argc || !parsePositiveInt(argv[++i], sz) || sz <= 0) {
                std::cerr << "Error: --block-size expects a positive integer\n";
                return 1;
            }
            cfg.fixed_block_size = static_cast<size_t>(sz);
        } else if (arg == "--cdf") {
            cfg.export_cdf = true;
        } else if (arg == "--save-results") {
            cfg.export_results = true;
        } else if (arg == "--output-dir") {
            if (i + 1 >= argc) {
                std::cerr << "Error: Missing --output-dir value\n";
                return 1;
            }
            cfg.output_dir = argv[++i];
        } else if (arg == "-q" || arg == "--quiet") {
            cfg.quiet = true;
        } else if (!arg.empty() && arg[0] == '-') {
            std::cerr << "Error: Unknown option: " << arg << "\n";
            printUsage(argv[0]);
            return 1;
        } else {
            positional.push_back(arg);
        }
    }

    if (positional.size() != 6) {
        std::cerr << "Error: Expected 6 positional arguments, got " << positional.size() << "\n";
        printUsage(argv[0]);
        return 1;
    }

    cfg.input_file = positional[0];
    if (!parsePositiveInt(positional[1].c_str(), cfg.window_size) ||
        !parsePositiveInt(positional[2].c_str(), cfg.lower_threshold) ||
        !parsePositiveInt(positional[3].c_str(), cfg.insert_threshold) ||
        !parsePositiveInt(positional[4].c_str(), cfg.upper_threshold) ||
        !parsePositiveInt(positional[5].c_str(), cfg.monitor_threshold)) {
        std::cerr << "Error: Numeric positional parameters must be valid integers\n";
        return 1;
    }

    bepro::PipelineStats stats;
    return bepro::runBeProPipeline(cfg, stats) ? 0 : 1;
}
