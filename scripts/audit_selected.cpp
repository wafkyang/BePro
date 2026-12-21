// Ex-post audit. The catalog is frozen before any diagnostic LZ4/xdelta call.
// Re-encoding chosen pairs never changes later admission or reference decisions.
#include <algorithm>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "bePro/journal_pipeline.h"

namespace {
using namespace journal;

Config audit_config(const std::string& variant) {
    Config c;
    c.exact = variant == "exact" || variant.rfind("exact-", 0) == 0;
    const auto mode = variant == "exact" ? "amortized" : (c.exact ? variant.substr(6) : variant);
    if (mode == "default" || mode == "bepro-j" || mode == "amortized") {
        c.refresh_mode = "amortized";
    } else if (mode == "fixed" || mode == "fixed-refresh") {
        c.refresh_mode = "fixed";
        c.refresh_margin = 0.30;
    } else if (mode == "off" || mode == "no-refresh") {
        c.refresh_mode = "off";
    } else {
        throw std::invalid_argument("unknown audit variant " + variant);
    }
    return c;
}

void audit(const std::string& path, const std::string& variant, const Config& config) {
    Pipeline pipeline(config);
    const auto s = pipeline.run(path);
    const auto& records = pipeline.catalog();
    std::ifstream f(path, std::ios::binary);
    std::vector<char> raw(FASTCDC_MAX_SIZE), base(FASTCDC_MAX_SIZE);
    std::vector<char> lz4(LZ4_compressBound(FASTCDC_MAX_SIZE));
    std::vector<char> delta(2 * FASTCDC_MAX_SIZE + 4096);
    const auto read = [&](const Record& rec, std::vector<char>& data) {
        f.seekg(static_cast<std::streamoff>(rec.offset));
        f.read(data.data(), static_cast<std::streamsize>(rec.len));
        if (!f) throw std::runtime_error("input read failed");
    };
    uint64_t total = 0, lz4_total = 0, delta_count = 0, delta_raw = 0, delta_lz4 = 0;
    uint64_t losses = 0, ties = 0, excess = 0, low_margin = 0, costly = 0;
    uint64_t in_band = 0, band_losses = 0, band_cost = 0, age = 0, ref_old = 0;
    const auto within_band = [](uint64_t bytes, uint64_t n) {
        return 100 * bytes >= 35 * n && 100 * bytes <= 49 * n;
    };
    for (const auto& target : records) {
        read(target, raw);
        int z = LZ4_compress_default(raw.data(), lz4.data(), int(target.len), int(lz4.size()));
        if (z <= 0) throw std::runtime_error("LZ4 failed");
        size_t l = std::min(size_t(target.len), size_t(z));
        lz4_total += l;
        if (target.ref == no_id) { total += l; continue; }
        ++delta_count;
        const Record& ref = records.at(target.ref);
        read(ref, base);
        age += target.offset - ref.offset;
        ref_old += ref.offset < s.bytes / 4;
        int D = xdelta3_compress_bounded(raw.data(), int(target.len), base.data(), int(ref.len),
                                         delta.data(), int(delta.size()), 1);
        if (D <= 0) throw std::runtime_error("selected Delta failed");
        const size_t d = size_t(D) + config.metadata;
        total += d;
        delta_raw += target.len;
        delta_lz4 += l;
        ties += d == l;
        low_margin += d < l && d * 10 > l * 7;
        costly += d * 10 > l * 7;
        const bool band = within_band(size_t(D), target.len);
        in_band += band;
        if (d > l) {
            ++losses;
            excess += d - l;
            if (band) { ++band_losses; band_cost += d - l; }
        }
    }
    if (s.unique != records.size() || s.delta != delta_count || s.stored != total)
        throw std::runtime_error("catalog size does not reproduce pipeline output");
    std::cout << std::setprecision(12) << std::filesystem::path(path).filename().string() << ','
              << variant << ',' << records.size() << ',' << s.unique_bytes << ',' << s.bytes << ','
              << lz4_total << ',' << ratio(lz4_total, s.unique_bytes) << ',' << ratio(lz4_total, s.bytes) << ','
              << total << ',' << ratio(s.bytes, total) << ',' << s.index.inserted << ',' << delta_count << ','
              << ratio(delta_lz4, delta_raw) << ',' << losses << ',' << ties << ',' << excess << ','
              << ratio(s.bytes, total - excess) << ',' << low_margin << ',' << costly << ','
              << in_band << ',' << band_losses << ',' << band_cost << ','
              << ratio(age, delta_count) / MiB << ',' << ref_old << ',' << s.unpaired << ','
              << config.refresh_mode << ',' << s.anchor_refreshes << ',' << s.refresh_cost << ','
              << s.anchor_reuses << '\n';
}
}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 3) throw std::invalid_argument(
            "usage: audit_selected default|amortized|fixed|off|exact|exact-fixed|exact-off input ...");
        const std::string mode = argv[1];
        const Config c = audit_config(mode);
        std::cout << "dataset,mode,unique,unique_bytes,total_bytes,lz4_bytes,lz4_over_unique,lz4_over_total,"
                     "stored,DRR,inserted,delta_blocks,delta_targets_lz4_over_raw,worse_than_L,equal_to_L,"
                     "excess_bytes,fixed_history_DRR,positive_below_30pct,all_below_30pct,"
                     "payload_35_49pct,band_worse,band_excess_bytes,mean_ref_distance_MiB,refs_in_first_quarter,unpaired,"
                     "refresh_mode,anchor_refreshes,refresh_cost_bytes,anchor_reuses\n";
        for (int i = 2; i < argc; ++i) audit(argv[i], mode, c);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
