#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <vector>

#include "journal_types.h"

namespace journal {

// IDs are appended in stream order. Logical order is monotone even after wrap,
// so a candidate's membership in a budgeted suffix can be tested by binary search.
class JournalIndex {
    struct Bucket {
        std::vector<Id> ids;
        size_t oldest = 0;

        Id newest(size_t rank) const {
            const size_t end = oldest > rank ? oldest : oldest + ids.size();
            return ids[end - rank - 1];
        }
        size_t find(Id id, size_t take, size_t& checks) const {
            size_t lo = 0, hi = take;
            while (lo < hi) {
                const size_t mid = lo + (hi - lo) / 2;
                const Id current = newest(mid);
                ++checks;
                if (current == id) return mid;
                if (current > id) lo = mid + 1;
                else hi = mid;
            }
            return take;
        }
    };
    using Table = std::unordered_map<uint32_t, Bucket>;
    static constexpr size_t node_bytes = sizeof(Table::value_type) + 2 * sizeof(void*);

    struct Plan {
        const Bucket* bucket;
        size_t table, take;
    };
    struct Vote {
        Id id;
        size_t k, first_rank, latest_bucket_rank;
    };

    const size_t depth_limit_;
    const bool rare_first_, im_;
    const uint64_t budget_bytes_;
    std::vector<Table> tables_;
    IndexStats stats_;
    size_t buckets_ = 0, entries_ = 0, reserved_ = 0;

    // Reused between queries. The open-addressed directory stores vote index + 1.
    std::vector<Plan> plan_;
    std::vector<Vote> votes_;
    std::vector<size_t> directory_;

    size_t plan(const Features& f, size_t budget) {
        plan_.clear();
        if (f.empty() || !budget) return 0;
        if (f.size() != tables_.size()) throw std::invalid_argument("feature count mismatch");
        for (size_t i = 0; i < f.size(); ++i) {
            auto it = tables_[i].find(f[i]);
            if (it != tables_[i].end()) plan_.push_back({&it->second, i, 0});
        }
        if (rare_first_) {
            std::sort(plan_.begin(), plan_.end(), [](const Plan& a, const Plan& b) {
                const size_t x = a.bucket->ids.size(), y = b.bucket->ids.size();
                return x < y || (x == y && a.table < b.table);
            });
        }
        // When B < m only the first B nonempty buckets receive a token.
        if (plan_.size() > budget) plan_.resize(budget);
        size_t left = budget;
        for (size_t i = 0; i < plan_.size(); ++i) {
            auto& p = plan_[i];
            p.take = std::min(p.bucket->ids.size(), left / (plan_.size() - i));
            left -= p.take;
        }
        return budget - left;
    }

    static bool can_win(const Vote& v, size_t remaining, const Match& best) {
        return v.k + remaining > best.k || (v.k + remaining == best.k && v.id >= best.id);
    }
    static void credit(Vote& v, size_t local_rank, Match& best) {
        ++v.k;
        v.latest_bucket_rank = local_rank;
        if (v.k > best.k || (v.k == best.k && v.id > best.id)) {
            best.id = v.id;
            best.k = v.k;
            best.rank = v.first_rank;
        }
    }

    // At most floor(log2(take))+1 comparisons per binary membership probe.
    bool probe_cheaper(size_t take) const {
        size_t cost = 0;
        for (size_t n = take; n; n >>= 1) ++cost;
        return votes_.size() <= take / cost;
    }

    // Budget the *persistent similarity index*. Reserve map growth slack and
    // charge every distinct bucket as if full. Halving makes global repacks rare.
    size_t allowedCapacity(size_t projected) const {
        const uint64_t fixed = tables_.size() * (sizeof(Table) + 16 * sizeof(void*));
        const uint64_t overhead = node_bytes + 4 * sizeof(void*);
        if (budget_bytes_ <= fixed) return 0;
        const uint64_t per_bucket = (budget_bytes_ - fixed) / projected;
        return per_bucket < overhead ? 0 : (per_bucket - overhead) / sizeof(Id);
    }
    bool fit(size_t projected) {
        const size_t allowed = allowedCapacity(projected);
        if (!allowed) return false;
        if (stats_.cap <= allowed) return true;
        while (stats_.cap > allowed) stats_.cap /= 2;
        for (auto& table : tables_) {
            for (auto& pair : table) {
                Bucket& b = pair.second;
                if (b.ids.capacity() <= stats_.cap) continue;
                const size_t keep = std::min(stats_.cap, b.ids.size());
                std::vector<Id> compact(keep);
                for (size_t j = 0; j < keep; ++j) compact[keep - 1 - j] = b.newest(j);
                reserved_ -= b.ids.capacity() - compact.capacity();
                stats_.evicted += b.ids.size() - keep;
                entries_ -= b.ids.size() - keep;
                b.ids.swap(compact);
                b.oldest = 0;
            }
        }
        return true;
    }

public:
    explicit JournalIndex(const Config& cfg)
        : depth_limit_(cfg.max_chain_depth), rare_first_(cfg.rare_first), im_(cfg.im),
          budget_bytes_(uint64_t(cfg.memory_budget_mb) << 20), tables_(cfg.features) {
        if (!cfg.features || !cfg.bucket_cap ||
            cfg.memory_budget_mb > (std::numeric_limits<uint64_t>::max() >> 20))
            throw std::invalid_argument("invalid journal index capacity");
        stats_.cap = cfg.bucket_cap;
        plan_.reserve(cfg.features);
    }

    // A refresh is worthwhile only if its depth-zero entry can actually be
    // published. No intervening insert is possible in the single-pass pipeline.
    //%5 \Function{CanAnchor}{$F$}
    //%5   \If{$F=\emptyset$ or $|F|\ne N$} \State \Return false \EndIf
    //%5   \If{$M=0$} \State \Return true \EndIf
    //%5   \State Compute projected capacity $A$ as in \textsc{Insert}, without repacking
    //%5   \State \Return $A\ge1$
    //%5 \EndFunction
    bool canAnchor(const Features& f) const {
        if (f.empty() || f.size() != tables_.size()) return false;
        if (!budget_bytes_) return true;
        size_t projected = buckets_;
        for (size_t i = 0; i < f.size(); ++i)
            projected += tables_[i].find(f[i]) == tables_[i].end();
        return allowedCapacity(projected) > 0;
    }

    //%2 \Function{Search}{$F,B,\mathit{prune}$}
    //%2   \State $P\gets$ nonempty buckets from the $|F|$ lookups in table order
    //%2   \If{rare-first enabled}
    //%2     \State Sort $P$ by increasing (length, table number)
    //%2   \EndIf
    //%2   \State $m\gets\min(B,|P|)$, $L\gets B$
    //%2   \For{$i=0,\ldots,m-1$}
    //%2     \State $a_i\gets\min(|P_i|,\lfloor L/(m-i)\rfloor)$, $L\gets L-a_i$
    //%2   \EndFor
    //%2   \State $V\gets\emptyset$, $(k,b)\gets(0,\bot)$, $o\gets0$, $h\gets0$
    //%2   \For{$i=0,\ldots,m-1$}
    //%2     \State $r\gets m-i$, $S\gets$ newest $a_i$ IDs of $P_i$ in descending order
    //%2     \If{$\mathit{prune}\land r<k\land |V|(1+\lfloor\log_2 a_i\rfloor)\le a_i$}
    //%2       \For{each $x\in V$ in order of first appearance}
    //%2         \If{$(V_x.c+r,x)\ge(k,b)$}
    //%2           \State Binary-search $S$ for $x$, adding ID comparisons to $h$
    //%2           \If{found at rank $j$}
    //%2             \State \Call{Credit}{$x,j$}
    //%2             \If{$k=|F|$} \State \textbf{go to} finish \EndIf
    //%2           \EndIf
    //%2         \EndIf
    //%2       \EndFor
    //%2     \Else
    //%2       \For{$j=0,\ldots,a_i-1$}
    //%2         \State $x\gets S_j$, $h\gets h+1$
    //%2         \If{$x\notin V$}
    //%2           \If{$\mathit{prune}\land r<k$} \State \textbf{continue} \EndIf
    //%2           \State $V_x\gets(c=0,\mathrm{first}=o+j,\mathrm{last}=j)$
    //%2         \EndIf
    //%2         \If{$\neg\mathit{prune}\lor(V_x.c+r,x)\ge(k,b)$}
    //%2           \State \Call{Credit}{$x,j$}
    //%2         \EndIf
    //%2         \If{$\mathit{prune}\land k=|F|$} \State \textbf{go to} finish \EndIf
    //%2       \EndFor
    //%2     \EndIf
    //%2     \State $o\gets o+a_i$
    //%2   \EndFor
    //%2   \State \textbf{finish} \Return $(b,k,V_b.\mathrm{first}\text{ or }0,h,B-L-h)$
    //%2 \EndFunction
    //%2 \Function{Credit}{$x,j$} \Comment{Updates the current search}
    //%2   \State $V_x.c\gets V_x.c+1$, $V_x.\mathrm{last}\gets j$
    //%2   \State $(k,b)\gets\max((k,b),(V_x.c,x))$
    //%2 \EndFunction
    Match search(const Features& f, size_t budget, bool prune = true) {
        Match best;
        const size_t planned = plan(f, budget);
        if (!planned) return best;
        votes_.clear();
        directory_.assign(2 * planned + 1, 0);
        size_t offset = 0;
        for (size_t i = 0; i < plan_.size(); ++i) {
            const auto& p = plan_[i];
            // r includes THIS bucket. With r == best.k an unseen, newer ID
            // can still tie and win. Always keep counting the leader's votes.
            const size_t r = plan_.size() - i;
            if (prune && r < best.k && probe_cheaper(p.take)) {
                for (auto& v : votes_) {
                    if (!can_win(v, r, best)) continue;
                    const size_t rank = p.bucket->find(v.id, p.take, best.checks);
                    if (rank < p.take) credit(v, rank, best);
                    // Full matches all appeared in the first bucket, newest first.
                    if (best.k == f.size()) break;
                }
            } else {
                for (size_t j = 0; j < p.take; ++j) {
                    const Id id = p.bucket->newest(j);
                    ++best.checks;
                    size_t slot = id % directory_.size();
                    while (directory_[slot] && votes_[directory_[slot] - 1].id != id) {
                        if (++slot == directory_.size()) slot = 0;
                    }
                    if (!directory_[slot]) {
                        if (prune && r < best.k) continue;
                        votes_.push_back({id, 0, offset + j, j});
                        directory_[slot] = votes_.size();
                    }
                    Vote& v = votes_[directory_[slot] - 1];
                    if (!prune || can_win(v, r, best)) credit(v, j, best);
                    if (prune && best.k == f.size()) break;
                }
            }
            if (prune && best.k == f.size()) break;
            offset += p.take;
        }
        best.pruned = planned - best.checks;
        return best;
    }

    //%5 \Function{Insert}{$x,F,d,k,g$}
    //%5   \If{$F=\emptyset\lor(D_{\max}>0\land d\ge D_{\max})$}
    //%5     \State Count one skipped block and \Return
    //%5   \EndIf
    //%5   \If{$\mathrm{IM}\land k\ge\lceil3|F|/4\rceil\land g\ge1/4$}
    //%5     \If{$\sum_i |T_i[F_i]|\ge |F|C/2$}
    //%5       \State Count one skipped block and \Return
    //%5     \EndIf
    //%5   \EndIf
    //%5   \If{$M>0$}
    //%5     \State $q\gets$ projected distinct bucket count after inserting $F$
    //%5     \State $w\gets$ pointer bytes, $u\gets$ map bytes, $v\gets$ map value bytes
    //%5     \State $A\gets\lfloor(\lfloor(M-|F|(u+16w))/q\rfloor-v-6w)/8\rfloor$
    //%5     \If{$A<1$} \State Count one skipped block and \Return \EndIf
    //%5     \If{$C>A$}
    //%5       \While{$C>A$} \State $C\gets\lfloor C/2\rfloor$ \EndWhile
    //%5       \State Repack oversized rings retaining the newest $C$ IDs, counting losses
    //%5     \EndIf
    //%5   \EndIf
    //%5   \For{each table $i$}
    //%5     \State Append $x$ to $T_i[F_i]$, overwriting and counting the oldest ID if full
    //%5   \EndFor
    //%5   \State Count one inserted block
    //%5 \EndFunction
    void insert(Id id, const Features& f, size_t depth, size_t k, double gain) {
        if (f.empty() || (depth_limit_ && depth >= depth_limit_)) {
            ++stats_.skipped;
            return;
        }
        if (f.size() != tables_.size()) throw std::invalid_argument("feature count mismatch");
        const bool redundant = im_ && k >= f.size() - f.size() / 4 && gain >= 0.25;
        if (redundant || budget_bytes_) {
            size_t fill = 0, projected = buckets_;
            for (size_t i = 0; i < f.size(); ++i) {
                auto it = tables_[i].find(f[i]);
                if (it == tables_[i].end()) ++projected;
                else fill += it->second.ids.size();
            }
            if ((redundant && double(fill) / f.size() >= 0.5 * stats_.cap) ||
                (budget_bytes_ && !fit(projected))) {
                ++stats_.skipped;
                return;
            }
        }
        for (size_t i = 0; i < f.size(); ++i) {
            auto result = tables_[i].try_emplace(f[i]);
            buckets_ += result.second;
            Bucket& b = result.first->second;
            if (b.ids.size() == stats_.cap) {
                b.ids[b.oldest] = id;
                if (++b.oldest == stats_.cap) b.oldest = 0;
                ++stats_.evicted;
            } else {
                if (b.ids.size() == b.ids.capacity()) {
                    const size_t old = b.ids.capacity();
                    b.ids.reserve(std::min(stats_.cap, old ? 2 * old : 1));
                    reserved_ += b.ids.capacity() - old;
                }
                b.ids.push_back(id);
                ++entries_;
            }
        }
        ++stats_.inserted;
    }

    IndexStats stats() const {
        IndexStats s = stats_;
        s.logical = buckets_ * sizeof(uint32_t) + entries_ * sizeof(Id);
        s.estimated = tables_.size() * sizeof(Table) + buckets_ * node_bytes + reserved_ * sizeof(Id);
        for (const auto& t : tables_) s.estimated += t.bucket_count() * sizeof(void*);
        return s;
    }
};

}  // namespace journal
