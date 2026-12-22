#pragma once

#include <algorithm>
#include <random>
#include <stdexcept>
#include "bePro/journal_types.h"
#include "util/gear_ranbd.h"

namespace journal {

inline bool isFinesse(const Config& c) {
    return c.scheme == "finesse-first" || c.scheme == "finesse-best";
}
inline bool isOdess(const Config& c) {
    return c.scheme == "odess-first" || c.scheme == "odess-best";
}
inline bool isPalantir(const Config& c) {
    return c.scheme == "palantir-first" || c.scheme == "palantir-best";
}
inline bool usesSuperFeatures(const Config& c) {
    return c.scheme == "ntrans-first" || c.scheme == "ntrans-best" ||
           isFinesse(c) || isOdess(c);
}

inline size_t featureCount(const Config& c) {
    if (isPalantir(c) && c.features != 12)
        throw std::invalid_argument("Palantir requires exactly 12 features");
    if (isOdess(c) && c.odess_direction != "max" && c.odess_direction != "min")
        throw std::invalid_argument("Odess direction must be min or max");
    size_t n = c.scheme == "argus" ? c.argus_bins : c.features;
    if (usesSuperFeatures(c)) {
        if (!c.sf_count || !c.sf_width || c.sf_count > SIZE_MAX / c.sf_width)
            throw std::invalid_argument("invalid super-feature dimensions");
        n = c.sf_count * c.sf_width;
        if (isFinesse(c) && n != c.features)
            throw std::invalid_argument("Finesse requires features = sf-count * sf-width");
    }
    if (!n || n > 1024) throw std::invalid_argument("feature/bin count must be in [1,1024]");
    return n;
}

// The two Rabin methods share the rolling polynomial. Finesse takes a raw
// maximum per subchunk, N-Trans takes affine maxima over the entire chunk.
class FeatureExtractor {
    enum class Kind { Rabin, Finesse, GearMin, GearMax, Argus };
    static Kind kind(const Config& c) {
        if (isFinesse(c)) return Kind::Finesse;
        if (c.scheme == "argus") return Kind::Argus;
        if (c.scheme == "ntrans-first" || c.scheme == "ntrans-best" ||
            (c.scheme == "bepro-j" && c.extractor == "rabin")) return Kind::Rabin;
        if (isOdess(c) && c.odess_direction == "max") return Kind::GearMax;
        return Kind::GearMin;
    }
public:
    explicit FeatureExtractor(const Config& c)
        : kind_(kind(c)), conference_(c.scheme == "ipdps-bepro"),
          count_(featureCount(c)), window_(c.window_size) {
        if (!window_) throw std::invalid_argument("zero Rabin window");
        if (kind_ == Kind::Rabin || kind_ == Kind::Finesse)
            for (size_t i = 1; i < window_; ++i) power_ = (power_ * base) % modulus;
        if (kind_ == Kind::Finesse) return;
        std::mt19937 gen(922);
        multiplier_.resize(count_);
        offset_.resize(count_);
        for (size_t i = 0; i < count_; ++i) {
            multiplier_[i] = gen() | 1U;
            offset_[i] = gen();
        }
    }

    Features extract(const unsigned char* data, size_t len,
                     std::vector<uint8_t>* valid = nullptr) const {
        if (valid) valid->clear();
        if (!data || !len) return {};
        if (kind_ == Kind::Finesse) {
            // Every sorted column requires a complete group. A missing
            // subchunk invalidates the sketch, not the genuine value zero.
            if (len < count_) return {};
            Features result(count_);
            for (size_t i = 0; i < count_; ++i) {
                const size_t begin = len * i / count_;
                const size_t end = len * (i + 1) / count_;
                rabin(data + begin, end - begin, [&](uint32_t fp) {
                    result[i] = std::max(result[i], fp);
                });
            }
            return result;
        }
        Features result(count_, kind_ == Kind::GearMin ? UINT32_MAX : 0U);
        if (kind_ == Kind::Rabin) {
            rabin(data, len, [&](uint32_t fp) { update<true>(result, fp); });
            return result;
        }
        if (kind_ == Kind::Argus) {
            if (!valid) throw std::invalid_argument("Argus requires a bin validity mask");
            valid->assign(count_, 0);
        }
        bool sampled = false;
        uint32_t hash = 0;
        for (size_t i = 0; i < len; ++i) {
            hash = (hash >> 1) + G[data[i]];
            if (hash & 0x2ac6U) continue;
            sampled = true;
            if (kind_ == Kind::Argus) {
                // The upper half is disjoint from the sampling mask.
                const size_t bin = (hash >> 16) % count_;
                (*valid)[bin] = 1;
                result[bin] = std::max(result[bin], affine(bin, hash));
            } else if (kind_ == Kind::GearMax) update<true>(result, hash);
            else update<false>(result, hash);
        }
        if (!sampled && !conference_) return {};
        return result;
    }

private:
    template<class Visitor>
    void rabin(const unsigned char* data, size_t len, Visitor visit) const {
        const size_t width = std::min(window_, len);
        uint64_t fp = 0;
        for (size_t i = 0; i < width; ++i) fp = (fp * base + data[i]) % modulus;
        visit(static_cast<uint32_t>(fp));
        // For a short subchunk there is only the initial window. Thus power_
        // is used only when width is the configured full window.
        for (size_t end = width; end < len; ++end) {
            const auto out = (data[end - width] * power_) % modulus;
            fp = ((fp + modulus - out) * base + data[end]) % modulus;
            visit(static_cast<uint32_t>(fp));
        }
    }
    uint32_t affine(size_t i, uint32_t fp) const { return multiplier_[i] * fp + offset_[i]; }
    template<bool maximum>
    void update(Features& values, uint32_t fp) const {
        for (size_t i = 0; i < count_; ++i) {
            const uint32_t h = affine(i, fp);
            if constexpr (maximum) values[i] = std::max(values[i], h);
            else values[i] = std::min(values[i], h);
        }
    }

    static constexpr uint64_t base = 37, modulus = 1000000007;
    Kind kind_;
    bool conference_;
    size_t count_, window_;
    uint64_t power_ = 1;
    Features multiplier_, offset_;
};

}  // namespace journal
