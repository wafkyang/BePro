# BePro

Official source code for **Achieving Better Benefits via Flexible Feature Matching in Post-Deduplication Delta Compression** (IPDPS 2025).

## BePro-J journal branch

Run `make -j4` to build the original programs, `build/bepro_journal` and `build/bench_suite`.
See the [journal design, measurements and replication guide](docs/JOURNAL_DESIGN_AND_BENCHMARK.md)
for the single-pass pipeline, all eight schemes, algorithm source and metric definitions.
BePro-J defaults to one-hop restoration and amortized anchor refresh with
`--refresh-beta 1.25`. Use `--refresh-mode fixed --refresh-margin 0.30` or
`--no-refresh` for the paired controls. The microbenchmark and TC runners
produce `comparison.csv` with per-stream median byte savings against the disabled policy.

```bash
build/bepro_journal INPUT --scheme bepro-j --verify-restore --exact-lz4-compare
REPS=3 build/bench_suite INPUT build/comparison
scripts/run_journal_microbench.sh
scripts/run_tc_experiments.sh INPUT_DIR NEW_OUTPUT_DIR
```

The remaining sections describe the original IPDPS programs.

## Overview

BePro improves post-deduplication delta compression by combining:

- **Flexible Feature Matching & Benefit Filtering (BF)**: evaluates partial feature matches against a lower threshold (`lowerThreshold`) before performing delta compression.
- **Index Manager (IM)**: selectively inserts blocks (`insertThreshold`) and evicts stale feature-table entries once buckets exceed the monitor limit.
- **Index Load Balancer (ILB)**: adaptively adjusts per-table lookup limits (`search_limits`) to balance compression ratio and search latency.

## Repository Structure

```text
.
├── Makefile                # Top-level cross-platform build, test, and sanitizer targets
├── bePro/
│   ├── bepro_index.h       # Core BePro feature extraction & adaptive index engine (all modes)
│   ├── pipeline.h          # Deduplication, similarity search, LZ4/xdelta3 compression & metrics
│   ├── main.cpp            # Unified CLI for BePro and all ablation variants
│   ├── best_fit.h          # Brute-force Best-Fit reference search index
│   ├── best_fit.cpp        # Multi-threaded Best-Fit upper-bound evaluator
│   └── Makefile            # Standalone Makefile for bePro targets
├── fastcdc-c/
│   ├── fastcdc.h           # FastCDC public API
│   ├── fastcdc_core.c      # Thread-safe FastCDC 64-bit chunking implementations
│   ├── fastcdc.c           # Standalone FastCDC CLI tool
│   └── Makefile
├── util/
│   ├── gear_ranbd.h        # 32-bit Gear hash table for Odess feature extraction
│   ├── tools.h             # Streaming FastCDC/fixed chunking, file I/O, timing helpers
│   ├── lz4.{h,c}           # Vendored LZ4 self-compression library
│   ├── xxhash.h            # Vendored xxHash64 library for exact deduplication
│   └── xdelta3/            # Vendored xdelta3 delta compression engine
└── tests/
    └── test_bepro.cpp      # Unit, integration, and regression tests
```

## Build Requirements

- A C11 and C++17 compatible compiler (`gcc`/`g++` or `clang`/`clang++`)
- POSIX threads (`pthread`)
- `make`

No external third-party libraries (such as OpenSSL or zlib) are required. Verified on both Linux and macOS (x86_64 and ARM64).

## Building

From the repository root:

```bash
# Build all binaries (build/bepro, build/bestfit, build/fastcdc64)
make

# Run unit and end-to-end regression tests
make test

# Run tests under UndefinedBehaviorSanitizer (strict mode)
make ubsan

# Run tests under AddressSanitizer + UndefinedBehaviorSanitizer
make sanitize

# Clean all build artifacts
make clean
```

You can also build directly inside `bePro/`:

```bash
cd bePro && make
```

## Usage

### BePro (Full & Ablation Variants)

```bash
./build/bepro <input_file> <window_size> <lowerThreshold> <insertThreshold> <upperThreshold> <monitor> [options]
```

**Options:**

| Option | Description |
| --- | --- |
| `--mode <mode>` | `full` (default), `no-bf` (w/o Benefit Filtering), `no-ilb` (w/o Index Load Balancer), `no-im` (w/o Index Manager), `position` (position-based eviction) |
| `--chunking <type>` | `fastcdc` (default) or `fixed` |
| `--cdc-method <1..4>` | FastCDC variant: `1`=origin, `2`=rolling2B, `3`=normalized (default), `4`=normalized2B |
| `--block-size <bytes>` | Block size when `--chunking fixed` is used (default: `8192`) |
| `--cdf` | Export per-block CDF statistics to CSV |
| `--save-results` | Export candidate reference block pairs to CSV |
| `--output-dir <dir>` | Output directory for exported CSV files (default: `.`) |
| `-q`, `--quiet` | Suppress interactive progress updates |

**Examples:**

```bash
# Run full BePro with FastCDC chunking
./build/bepro /path/to/dataset 32 2 4 5 1024

# Run ablation variants
./build/bepro /path/to/dataset 32 2 4 5 1024 --mode no-bf
./build/bepro /path/to/dataset 32 2 4 5 1024 --mode no-ilb
./build/bepro /path/to/dataset 32 2 4 5 1024 --mode no-im

# Export CDF and candidate CSV files to ./results
./build/bepro /path/to/dataset 32 2 4 5 1024 --cdf --save-results --output-dir ./results
```

### Best-Fit (Theoretical Upper-Bound Evaluator)

```bash
./build/bestfit <input_file> <window_size> <feature_num> [--threads N] [--save-blocks] [--output-dir dir]
```

### Standalone FastCDC Tool

```bash
./build/fastcdc64 <input_file> [method: 1..4]
```

## Output Metrics

- **DRR**: Data Reduction Ratio (`original_size / compressed_size`)
- **DCE**: Delta Compression Efficiency (`delta_reduced_bytes / delta_blocks`)
- **SRC**: Similar Reference Chunk ratio (`delta_blocks / non_dedup_blocks`)
- **AFT / AIT / ADT**: Average Feature / Indexing / Delta compression time (`us/block`)
- **FME**: Feature index Memory Efficiency (`index_memory_bytes / file_size`)
- **Throughput**: Processing throughput (`MB/s`)

## Datasets

- **Scilab**: https://github.com/scilab/scilab/tags
- **LNX**: https://github.com/torvalds/linux/tags
- **TAR**: http://ftp.gnu.org/gnu/
- **VM**: https://www.osboxes.org/vmware-images/
- **SOF**: https://www.brentozar.com/archive/2015/10/how-to-download-the-stack-overflow-database-via-bittorrent/
- **SYN**: 10 synthetic backups of SOF_2010 simulating file additions, deletions, and modifications

## Acknowledgements

Some components reference DeepSketch and FastCDC:

- **DeepSketch**: *A New Machine Learning-Based Reference Search Technique for Post-Deduplication Delta Compression* (USENIX FAST 2022) — https://github.com/dgist-datalab/deepsketch-fast2022
- **FastCDC**: *A Fast and Efficient Content-Defined Chunking Approach for Data Deduplication* (USENIX ATC 2016) — https://github.com/wxiacode/FastCDC-c
