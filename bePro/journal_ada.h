#pragma once

#include <algorithm>
#include <optional>
#include "bePro/journal_types.h"

namespace journal {

// Historical adaptive prototype. Keep its payload/raw objective separate from
// BePro-J's paired LZ4-relative gain and from the on-disk cost comparison.
class AdaControl {
    double benefit_, insertion_, max_insert_;
    uint64_t saved_ = 0, bytes_ = 0, observations_ = 0;
public:
    explicit AdaControl(const Config& c)
        : benefit_(c.lower), insertion_(c.insert_threshold),
          max_insert_(c.features ? c.features - 1 : 0) {}

    bool admit(const Match& m) const {
        return m.id != no_id && m.k > 0 && m.k >= benefit_;
    }
    void feedback(const Match& m, size_t raw, std::optional<size_t> payload, bool selected) {
        if (m.id == no_id || !m.k || !raw) return;
        const double k = m.k;
        if (k < benefit_) {
            // A rejected match adjusts only the admission threshold.
            benefit_ = std::max(1.0, (benefit_ + k) / 2);
            return;
        }
        if (!payload || !*payload) return;  // encoder failure
        ++observations_;
        const double gain = 1.0 - double(*payload) / raw;
        const bool better = gain > global();
        benefit_ = std::max(1.0, better ? (3 * benefit_ - k) / 2 : (benefit_ + k) / 2);
        if (better ? k < insertion_ : k > insertion_)
            insertion_ = std::min(max_insert_, (insertion_ + k) / 2);
        // Compare against the previous G, then include a winning Delta once.
        if (selected && *payload < raw) {
            saved_ += raw - *payload;
            bytes_ += raw;
        }
    }
    double benefit() const { return benefit_; }
    double insertion() const { return insertion_; }
    double global() const { return bytes_ ? double(saved_) / bytes_ : 0; }
    uint64_t observations() const { return observations_; }
};

}  // namespace journal
