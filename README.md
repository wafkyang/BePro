# BePro

Official source code for **Achieving Better Benefits via Flexible Feature Matching in Post-Deduplication Delta Compression** (IPDPS 2025).

## BePro-J journal branch

`build/bepro_journal` runs 13 main schemes and the sampled `gear-bestfit` diagnostic.
They share a single FastCDC pass, XXH64 with byte verification, LZ4, xdelta3,
stage timers and a one-hop restore limit by default. BePro-J uses amortized
anchor refresh with `--refresh-beta 1.25`. Compare with
`--refresh-mode fixed --refresh-margin 0.30` and `--no-refresh`.
See the [design, measurements and replication guide](docs/JOURNAL_DESIGN_AND_BENCHMARK.md)
for the algorithm, audit, all metrics and cluster commands.

```bash
make -j4 && make test && make sanitize && make ubsan && make check-algorithms
build/bepro_journal INPUT --scheme bepro-j --verify-restore --exact-lz4-compare
build/bepro_journal --manifest path/to/experiment-manifest.tsv --scheme bepro-j --verify-restore
build/bepro_journal --manifest path/to/experiment-manifest.tsv --max-files 10 --scheme bepro-j
build/bepro_journal INPUT --scheme argus --argus-bins 12 --bucket-cap 4096
REPS=3 build/bench_suite INPUT build/comparison
REPS=3 MIB=12 ORACLE_STRIDE=10 scripts/run_journal_microbench.sh
VERIFY=1 REPS=1 MIB=12 ORACLE_STRIDE=10 scripts/run_journal_microbench.sh build/restore-new
scripts/run_tc_experiments.sh INPUT_DIR NEW_OUTPUT_DIR
DATASETS='CHM=archive 01.bin,VMS=images.bin' REPS=1 VERIFY=1 \
  scripts/run_tc_experiments.sh INPUT_DIR NEW_CUSTOM_DIR
```

Use a fresh output directory per run. The TC runner defaults to `Scilab LNX CHM WEB VMS SOF SYN`
with a `.bin` suffix. `summary.csv` contains per-run data, `medians.csv` aggregates
repetitions, and `comparison.csv` compares refresh policies on each stream.
The combined `tc_main.tex` contains standalone tables for the main schemes.

### External baseline and prototype audit

First chooses the newest ID in the first matching table. Best maximizes
the number of matching super-features, breaking ties by newest ID.

| Method | Changes in the journal runner |
| --- | --- |
| Finesse | Bound each Rabin window by the subchunk length, skip incomplete sketches, validate dimensions and sort before transposing. |
| N-Trans | Bound short windows and vote across SF hits even if their intersection is empty. |
| Odess | Use the original Gear maxima and transposed groups. Skip empty samples. Use `--odess-direction min` for the shared feature control. |
| Palantir | Require 12 Gear minima and search 3, 4, then 6 tables. Skip empty samples and suppress insertion on a first-tier hit. |
| Argus | Use high 16-bit prefixes, a validity flag and affine pair per bin, read-only lookup and full voting over retained IDs. Default to 12 bins and 4,096 IDs per bucket. |
| IPDPS / Ada | Keep distinct table limits. Ada checks the reference before reading and only observes actual encoded payloads. |
| xdelta3 | Use valid zero-length decoder ranges for empty VCDIFF sections and check ADD lengths before pointer arithmetic. |

### Synthetic results

Each cell gives **DRR / end-to-end MiB/s**, the per-metric medians of three runs
on macOS ARM64. A is a skewed web stream, B mixes low similarity and noise,
C contains versioned code, and D switches among these workloads. Each stream
is 12 MiB. [Raw runs](docs/measurements/summary.csv) and
[restore checks](docs/measurements/verified.csv) are separate.

| Scheme | A | B | C | D |
| --- | ---: | ---: | ---: | ---: |
| dedup-lz4 | 1.0042 / 1804.9 | 1.0016 / 1899.6 | 3.1424 / 801.1 | 1.5246 / 1116.4 |
| finesse-first | 1.1020 / 216.1 | 1.0016 / 233.1 | 10.3815 / 170.3 | 1.8922 / 193.3 |
| finesse-best | 1.1020 / 215.1 | 1.0016 / 231.9 | 10.3815 / 172.8 | 1.8922 / 195.8 |
| ntrans-first | 1.1250 / 205.8 | 1.0016 / 229.3 | 12.7207 / 157.8 | 1.9452 / 189.6 |
| ntrans-best | 1.1250 / 208.9 | 1.0016 / 228.9 | 12.7207 / 158.3 | 1.9452 / 186.6 |
| odess-first | 1.1248 / 628.1 | 1.0016 / 857.5 | 11.9939 / 246.2 | 1.9305 / 403.2 |
| odess-best | 1.1248 / 622.0 | 1.0016 / 860.9 | 12.0471 / 252.7 | 1.9305 / 386.3 |
| palantir-first | 1.1337 / 577.3 | 1.0020 / 653.9 | 8.1221 / 125.3 | 1.8738 / 212.1 |
| palantir-best | 1.1337 / 561.9 | 1.0020 / 648.3 | 8.1507 / 125.5 | 1.8754 / 210.7 |
| argus | 1.0369 / 68.9 | 1.0089 / 122.8 | 5.3289 / 74.5 | 1.7296 / 85.9 |
| ipdps-bepro | 1.1314 / 487.7 | 1.0020 / 678.7 | 11.0357 / 174.2 | 1.9327 / 296.1 |
| ada-bepro | 1.0571 / 64.9 | 1.0057 / 209.6 | 11.2239 / 185.7 | 1.9308 / 150.1 |
| bepro-j | 1.1292 / 396.3 | 1.0025 / 506.2 | 12.5183 / 196.2 | 1.9279 / 272.3 |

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

No external third-party libraries (such as OpenSSL or zlib) are required. This journal benchmark was run on macOS ARM64.

## Building

From the repository root:

```bash
# Build the original programs, journal CLI and benchmark runner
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
