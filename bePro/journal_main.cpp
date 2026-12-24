#include <charconv>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include "bePro/journal_pipeline.h"

namespace {
void usage() {
    std::cout << R"(Usage: bepro_journal [INPUT | --manifest MANIFEST] [options]
  --input PATH  --manifest PATH (TSV with path column or one file per line)  --max-files N (0 = all)
  --scheme dedup-lz4|finesse-first|finesse-best|ntrans-first|ntrans-best|odess-first|odess-best
           palantir-first|palantir-best|argus|ipdps-bepro|ada-bepro|bepro-j|gear-bestfit
  --verify-restore  --exact-lz4-compare  --lz4-fallback-ratio 0.5  --metadata-bytes 8
  --cal-period 16  --lz4-alpha 0.1
  --refresh-mode amortized|fixed|off  --no-refresh (alias for off)
  --refresh-beta 1.25 (amortized, >=1)  --refresh-margin 0.30 (fixed)
  --max-chain-depth 1 (0 = unlimited)  --feature-extractor gear|rabin  --features 12
  --budget 512  --budget-min 32  --budget-max 8192  --bucket-cap 4096  --memory-budget-mb 0
  --window 100  --warm 8  --probe-period 32  --alpha 0.2  --tau-gain 0.02
  --rho-low 0.1  --rho-high 0.3  --eta-expand 0.05
  --no-rare-first  --no-prune  --no-adaptive-gf  --no-budget-ctrl  --no-im
  --sf-count 3  --sf-width 4  --rabin-window 32  --odess-direction max|min
  --argus-bins 12 (independent of --features, --bucket-cap limits each Argus bucket)
  --lower-threshold 2  --insert-threshold 4  --monitor 1024 (IPDPS and Ada default to 5 features)
  --sample-stride 1  --top-k 5 (gear-bestfit)
  --threads 1 (>=1, parallel sampled gear-bestfit evaluation only)
  --oracle-max-candidates 0 (gear-bestfit only, 0 = all, positive = approximate ranked prefix)
  --trace-csv PATH  --csv  --baseline-bytes N (independent dedup-lz4 result for fast mode)
)";
}

size_t integer(std::string_view s) {
    size_t n = 0;
    auto r = std::from_chars(s.data(), s.data() + s.size(), n);
    if (r.ec != std::errc{} || r.ptr != s.data() + s.size())
        throw std::invalid_argument("invalid unsigned integer " + std::string(s));
    return n;
}

double fraction(const std::string& s) {
    size_t pos = 0;
    const auto x = std::stod(s, &pos);
    if (pos != s.size() || !std::isfinite(x) || x < 0 || x > 1)
        throw std::invalid_argument("expected a fraction in [0,1]");
    return x;
}
}  // namespace

int main(int argc, char** argv) {
    using namespace journal;
    try {
        Config c;
        bool csv = false, explicit_n = false, min_set = false, max_set = false, explicit_extractor = false;
        bool mode_set = false, margin_set = false, oracle_cap_set = false;
        bool bins_set = false, direction_set = false, sf_set = false, width_set = false;
        uint64_t base = 0;
        std::string input;
        for (int i = 1; i < argc; ++i) {
            const std::string flag = argv[i];
            auto arg = [&]() -> std::string {
                if (++i >= argc) throw std::invalid_argument("missing value for " + flag);
                return argv[i];
            };
            if (flag == "--help" || flag == "-h") { usage(); return 0; }
            else if (flag == "--scheme") c.scheme = arg();
            else if (flag == "--feature-extractor") { c.extractor = arg(); explicit_extractor = true; }
            else if (flag == "--features") { c.features = integer(arg()); explicit_n = true; }
            else if (flag == "--max-chain-depth") c.max_chain_depth = integer(arg());
            else if (flag == "--metadata-bytes") c.metadata = integer(arg());
            else if (flag == "--lz4-fallback-ratio") c.fallback_ratio = fraction(arg());
            else if (flag == "--cal-period") c.cal_period = integer(arg());
            else if (flag == "--lz4-alpha") c.lz4_alpha = fraction(arg());
            else if (flag == "--refresh-margin") { c.refresh_margin = fraction(arg()); margin_set = true; }
            else if (flag == "--refresh-mode") { c.refresh_mode = arg(); mode_set = true; }
            else if (flag == "--no-refresh") { c.refresh_mode = "off"; mode_set = true; }
            else if (flag == "--refresh-beta") {
                const auto value = arg();
                size_t end = 0;
                c.refresh_beta = std::stod(value, &end);
                if (end != value.size() || !std::isfinite(c.refresh_beta) || c.refresh_beta < 1)
                    throw std::invalid_argument("refresh-beta must be finite and >= 1");
            }
            else if (flag == "--budget") c.budget = integer(arg());
            else if (flag == "--budget-min") { c.budget_min = integer(arg()); min_set = true; }
            else if (flag == "--budget-max") { c.budget_max = integer(arg()); max_set = true; }
            else if (flag == "--bucket-cap") c.bucket_cap = integer(arg());
            else if (flag == "--memory-budget-mb") c.memory_budget_mb = integer(arg());
            else if (flag == "--window") c.window = integer(arg());
            else if (flag == "--warm") c.warm = integer(arg());
            else if (flag == "--probe-period") c.probe_period = integer(arg());
            else if (flag == "--alpha") c.alpha = fraction(arg());
            else if (flag == "--tau-gain") c.tau = fraction(arg());
            else if (flag == "--rho-low") c.rho_low = fraction(arg());
            else if (flag == "--rho-high") c.rho_high = fraction(arg());
            else if (flag == "--eta-expand") c.eta_expand = fraction(arg());
            else if (flag == "--lower-threshold") c.lower = integer(arg());
            else if (flag == "--insert-threshold") c.insert_threshold = integer(arg());
            else if (flag == "--monitor") c.monitor = integer(arg());
            else if (flag == "--sf-count") { c.sf_count = integer(arg()); sf_set = true; }
            else if (flag == "--sf-width") { c.sf_width = integer(arg()); width_set = true; }
            else if (flag == "--argus-bins") { c.argus_bins = integer(arg()); bins_set = true; }
            else if (flag == "--odess-direction") { c.odess_direction = arg(); direction_set = true; }
            else if (flag == "--rabin-window") c.window_size = integer(arg());
            else if (flag == "--sample-stride") c.sample_stride = integer(arg());
            else if (flag == "--top-k") c.top_k = integer(arg());
            else if (flag == "--threads") c.threads = integer(arg());
            else if (flag == "--oracle-max-candidates") {
                c.oracle_max_candidates = integer(arg());
                oracle_cap_set = true;
            }
            else if (flag == "--no-rare-first") c.rare_first = false;
            else if (flag == "--no-prune") c.prune = false;
            else if (flag == "--no-adaptive-gf") c.adaptive_gf = false;
            else if (flag == "--no-budget-ctrl") c.budget_ctrl = false;
            else if (flag == "--no-im") c.im = false;
            else if (flag == "--exact-lz4-compare") c.exact = true;
            else if (flag == "--verify-restore") c.verify = true;
            else if (flag == "--trace-csv") c.trace_csv = arg();
            else if (flag == "--csv") csv = true;
            else if (flag == "--baseline-bytes") base = integer(arg());
            else if (flag == "--manifest" && input.empty()) { input = arg(); c.manifest = true; }
            else if (flag == "--max-files") c.max_files = integer(arg());
            else if (flag == "--input" && input.empty()) input = arg();
            else if (!flag.empty() && flag.front() != '-' && input.empty()) input = flag;
            else throw std::invalid_argument("unknown or extra argument " + flag);
        }
        if (input.empty()) { usage(); return 2; }
        if (c.max_files && !c.manifest)
            throw std::invalid_argument("--max-files requires --manifest");
        // Old commands with a margin but no mode retain the fixed policy.
        if (margin_set && !mode_set) c.refresh_mode = "fixed";
        if (!usesSuperFeatures(c) && !isPalantir(c) && c.scheme != "argus" &&
            c.scheme != "ada-bepro" && c.scheme != "ipdps-bepro" && c.scheme != "bepro-j" &&
            c.scheme != "dedup-lz4" && c.scheme != "gear-bestfit")
            throw std::invalid_argument("unknown scheme " + c.scheme);
        if (bins_set && c.scheme != "argus") throw std::invalid_argument("--argus-bins is for Argus only");
        if (oracle_cap_set && c.scheme != "gear-bestfit")
            throw std::invalid_argument("--oracle-max-candidates is for gear-bestfit only");
        if (direction_set && !isOdess(c)) throw std::invalid_argument("--odess-direction is for Odess only");
        if ((sf_set || width_set) && !usesSuperFeatures(c))
            throw std::invalid_argument("configurable SF dimensions require Finesse, N-Trans or Odess");
        if ((c.scheme == "ipdps-bepro" || c.scheme == "ada-bepro") && !explicit_n) c.features = 5;
        if (usesSuperFeatures(c)) {
            if (!c.sf_count || !c.sf_width || c.sf_count > SIZE_MAX / c.sf_width)
                throw std::invalid_argument("invalid super-feature dimensions");
            if (explicit_n && !width_set && !(c.features % c.sf_count)) c.sf_width = c.features / c.sf_count;
            if (explicit_n && c.features != c.sf_count * c.sf_width)
                throw std::invalid_argument("features must equal sf-count times sf-width");
            c.features = c.sf_count * c.sf_width;
        }
        if (explicit_extractor && c.scheme != "bepro-j")
            throw std::invalid_argument("feature-extractor is for bepro-j only");
        if (c.extractor != "gear" && c.extractor != "rabin")
            throw std::invalid_argument("unknown extractor");
        if (!min_set) c.budget_min = std::min(c.budget_min, c.budget);
        if (!max_set) c.budget_max = std::max(c.budget_max, c.budget);
        if (!c.features || c.features > 1024 || !c.window_size || c.window_size > FASTCDC_MAX_SIZE ||
            !c.window || c.window > 10000000 || !c.monitor || !c.bucket_cap || !c.budget_min ||
            c.budget_min > c.budget || c.budget > c.budget_max || c.budget_max > SIZE_MAX / 4 ||
            !c.probe_period || !c.warm || !c.alpha || !c.cal_period || !c.lz4_alpha ||
            c.rho_low >= c.rho_high ||
            !c.sample_stride || !c.top_k || c.metadata > FASTCDC_MAX_SIZE)
            throw std::invalid_argument("invalid bounds, count or control parameter");
        Pipeline pipeline(c);
        const Stats s = pipeline.run(input);
        if (base && (base < s.paired_base + s.unpaired || base > s.paired_base + s.unpaired_raw))
            throw std::invalid_argument("inconsistent independent baseline size");
        report(std::cout, c, s, csv, base);
    } catch (const std::exception& ex) {
        std::cerr << "bepro_journal: " << ex.what() << '\n';
        return 1;
    }
}
