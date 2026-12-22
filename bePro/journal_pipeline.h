#pragma once

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <unistd.h>

#include "bePro/baselines.h"
#include "bePro/bepro_journal.h"
#include "bePro/journal_metrics.h"
#include "fastcdc-c/fastcdc.h"
#include "util/lz4.h"
#include "util/xdelta3/xdelta3.h"

namespace journal {
static_assert(FASTCDC_MAX_SIZE <= UINT16_MAX, "chunk length must fit in the catalog");
struct Record {
    uint64_t offset;
    Id ref;
    size_t depth;
    uint32_t reuse_count;
    uint16_t len;
    bool refreshed = false, inserted_depth0 = false;
};

// Sequential targets and random reference reads use the same immutable file.
// pread never moves the FastCDC cursor. No chunk-offset prepass or raw cache.
class Pipeline {
    const Config c;
    const bool is_j, dedup_only, oracle, adaptive;
    FeatureExtractor extractor;
    std::vector<uint8_t> valid_bins;
    JournalIndex index;
    BaselineIndex baseline;
    Admission gf;
    Budget budget;
    RefreshController refresh_ctrl;
    Stats s;
    std::vector<Record> records;
    std::unordered_multimap<uint64_t, Id> hashes;
    std::vector<uint64_t> latency;
    std::vector<char> base, trial, delta, compressed, restored;
    int fd = -1;
    static constexpr size_t max_len = FASTCDC_MAX_SIZE;
    static constexpr size_t inf = SIZE_MAX;

    void read(const Record& r) {
        size_t done = 0;
        while (done < r.len) {
            const ssize_t n = ::pread(fd, base.data() + done, r.len - done,
                                      static_cast<off_t>(r.offset + done));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) throw std::runtime_error("short reference read");
            done += static_cast<size_t>(n);
        }
    }

    bool duplicate(const char* p, size_t n) {
        const auto h = XXH64(p, n, 0);
        const auto range = hashes.equal_range(h);
        for (auto it = range.first; it != range.second; ++it) {
            const Record& r = records.at(it->second);
            if (r.len != n) continue;
            read(r);
            if (!std::memcmp(p, base.data(), n)) return true;
        }
        hashes.emplace(h, records.size());
        return false;
    }

    size_t attempt(const char* p, size_t n, Id id) {
        const Record& r = records.at(id);
        if (c.max_chain_depth && r.depth >= c.max_chain_depth)
            throw std::logic_error("ineligible reference");
        auto start = Clock::now();
        read(r);
        s.ns[ReadBase] += since(start);
        start = Clock::now();
        const int d = xdelta3_compress_bounded(p, int(n), base.data(), int(r.len),
                                                trial.data(), int(trial.size()), 1);
        s.ns[Delta] += since(start);
        ++s.attempts;
        if (d <= 0) { ++s.failed; return inf; }
        return size_t(d) + c.metadata;
    }

    size_t self(const char* p, size_t n) {
        const auto start = Clock::now();
        const int l = LZ4_compress_default(p, compressed.data(), int(n), int(compressed.size()));
        s.ns[Self] += since(start);
        ++s.self_calls;
        if (l <= 0) throw std::runtime_error("LZ4 compression failed");
        const size_t bytes = std::min(n, size_t(l));
        s.lz4_ratio += c.lz4_alpha * (ratio(bytes, n) - s.lz4_ratio);
        return bytes;
    }

    bool needsSelf(size_t d, size_t n, bool sampled, bool leaf) {
        if (d >= n || c.exact || sampled) return true;  // includes failed attempts
        const double expected = s.lz4_ratio * n;
        if (d - c.metadata > c.fallback_ratio * expected) return true;
        // Compare full cost here so metadata cannot hide a refresh or a probe.
        if (leaf && d > refresh_ctrl.fastLimit() * expected) return true;
        if (++s.fast_hits % c.cal_period) return false;
        ++s.calibrations;
        return true;
    }

    void verify(const char* p, const Record& r, size_t bytes) {
        const auto start = Clock::now();
        int decoded;
        if (r.ref != no_id) {
            // Induction: every earlier reference has already decoded byte-for-byte.
            const Record& parent = records.at(r.ref);
            read(parent);
            decoded = xdelta3_compress_bounded(delta.data(), int(bytes - c.metadata),
                base.data(), int(parent.len), restored.data(), int(restored.size()), 0);
        } else if (bytes < r.len) {
            decoded = LZ4_decompress_safe(compressed.data(), restored.data(),
                                          int(bytes), int(restored.size()));
        } else {
            std::memcpy(restored.data(), p, r.len);
            decoded = int(r.len);
        }
        if (decoded != int(r.len) || std::memcmp(p, restored.data(), r.len))
            throw std::runtime_error("restore mismatch at offset " + std::to_string(r.offset));
        ++s.verified;
        s.ns[Verify] += since(start);
    }

    std::optional<size_t> encode(const char* p, size_t n, const Match& m,
                                 const Features& f, Signal& x, Record& r) {
        const bool accepted = m.id != no_id && (is_j ? gf.admit(m.k) : baseline.admit(m));
        if (!accepted && m.id != no_id) ++s.rejected;
        const bool sampled = oracle && records.size() % c.sample_stride == 0;
        size_t d = inf, first = inf, top = inf;
        Id winner = no_id;
        const size_t tries = sampled ? baseline.ranked().size() : size_t(accepted);
        const uint64_t before = s.ns[Delta] + s.ns[Self];
        for (size_t j = 0; j < tries; ++j) {
            const Id id = sampled ? baseline.ranked()[j] : m.id;
            const size_t cost = attempt(p, n, id);
            if (!j) first = cost;
            if (j < c.top_k) top = std::min(top, cost);
            if (cost < d || (cost != inf && cost == d && id > winner)) {
                d = cost;
                winner = id;
                trial.swap(delta);
            }
        }
        const bool leaf = refresh_ctrl.enabled() &&
                          winner != no_id && records.at(winner).depth + 1 >= c.max_chain_depth;
        const bool paired = needsSelf(d, n, sampled, leaf);
        const size_t l = paired ? self(p, n) : n;
        x.encode = s.ns[Delta] + s.ns[Self] - before;
        const size_t potential = paired ? l - std::min(d, l) : 0;
        if (leaf && potential && refresh_ctrl.opportunity(d, l)) {
            const auto start = Clock::now();
            const bool eligible = index.canAnchor(f);
            s.ns[Insert] += since(start);
            if (!eligible) ++s.refresh_blocked;
            else if (refresh_ctrl.shouldRefresh(d, l)) {
                r.refreshed = true;
                ++s.anchor_refreshes;
                s.refresh_cost += potential;
            }
        }
        if (paired) {
            if (tries) ++s.paired_attempts;
            s.paired_base += l;
            x.gain = r.refreshed ? 0 : potential;
            s.observed_gain += x.gain;
        } else {
            ++s.unpaired;
            s.unpaired_raw += n;
        }
        if (sampled) {
            ++s.samples;
            if (d < l) {
                ++s.positive;
                s.recall += top == d;
                s.regret += std::min(first, l) - d;
                s.regret_k += std::min(top, l) - d;
                s.oracle_gain += l - d;
            }
        }
        const bool use_delta = d < l && !r.refreshed;
        if (use_delta) {
            ++s.delta;
            r.ref = winner;
            Record& parent = records.at(winner);
            r.depth = parent.depth + 1;
            const bool young = records.size() - winner <= c.window;
            if (parent.refreshed) {
                ++s.anchor_reuses;
                if (young) ++parent.reuse_count;
                else refresh_ctrl.lateReuse();
            }
            if (is_j && paired && (young || parent.refreshed)) refresh_ctrl.sample(ratio(d, l));
        } else if (l < n) ++s.lz4;
        else ++s.raw;
        const size_t bytes = use_delta ? d : l;
        s.stored += bytes;
        if (c.verify) verify(p, r, bytes);
        if (is_j && accepted) {
            // Admission learns the measured candidate quality. Accounting,
            // budget feedback and redundancy use the representation actually stored.
            if (paired) gf.observe(m.k, ratio(potential, n));
            else gf.unpaired(m.k);
        }
        if (winner == no_id) return std::nullopt;
        return d - c.metadata;
    }

    //%1 \State $\hat r\gets1$, $j\gets0$, \Call{InitRefresh}{} \Comment{BePro-J}
    //%1 \For{each normalized FastCDC target $t$ of length $a$}
    //%1   \State Look up $\mathrm{XXH64}(t,0)$ and compare equal-length hits bytewise
    //%1   \If{duplicate} \State Reuse the canonical ID and \textbf{continue} \EndIf
    //%1   \State $x\gets$ next unique ID, $F\gets$ Gear minima or Rabin maxima of $t$
    //%1   \State $(b,k,z,h,p)\gets$ \Call{Search}{$F,B,\mathit{prune}$}
    //%1   \State $u\gets (b\ne\bot)\land$ \Call{Admit}{$k$}, $D\gets\infty$
    //%1   \If{$u$}
    //%1     \State Read reference $b$, run xdelta3 and set $D$ to its size on success
    //%1   \EndIf
    //%1   \State $d\gets D+M_{\rm meta}$, $L\gets a$, $E\gets\hat r a$
    //%1   \State $\ell\gets (\mathrm{mode}\ne\mathrm{off})\land(D<\infty)\land(d_b+1\ge D_{\max})$
    //%1   \If{$\ell$} \State $(\theta,\phi)\gets$ \Call{Limits}{} \EndIf
    //%1   \State $v\gets (d\ge a)\lor\mathit{exact}\lor(D>\lambda E)$
    //%1   \State $v\gets v\lor(\ell\land d>\phi E)$
    //%1   \If{$\neg v$}
    //%1     \State $j\gets j+1$, $v\gets(j\bmod P_{\rm cal}=0)$
    //%1     \If{$v$} \State Count one calibration \EndIf
    //%1   \EndIf
    //%1   \If{$v$}
    //%1     \State $L\gets\min(a,|\mathrm{LZ4}(t)|)$
    //%1     \State $\hat r\gets\hat r+\alpha_L(L/a-\hat r)$
    //%1   \EndIf
    //%1   \State $y\gets L-\min(L,d)$ if $v$, else $0$
    //%1   \State $R_x\gets\mathrm{false}$, $U_x\gets0$
    //%1   \If{$\ell\land y>0$ and \Call{Opportunity}{$d,L,\phi$}}
    //%1     \If{\Call{CanAnchor}{$F$}}
    //%1       \State $R_x\gets$ \Call{ShouldRefresh}{$d,L,\theta,\phi$}
    //%1       \If{$R_x$} \State Count one refresh and charge $y$ to refresh cost \EndIf
    //%1     \Else \State Count a blocked opportunity \EndIf
    //%1   \EndIf
    //%1   \State $g\gets 0$ if $R_x$, else $y$
    //%1   \If{$d<L\land\neg R_x$}
    //%1     \State Select Delta with reference $b$, $d_x\gets d_b+1$, $s\gets d$
    //%1     \State \Call{SelectedDelta}{$x,b,v,d,L$}
    //%1   \Else
    //%1     \State Select LZ4 if $L<a$, else raw, $d_x\gets0$, $s\gets L$
    //%1   \EndIf
    //%1   \State Charge $s$ bytes, optionally decode and compare with $t$
    //%1   \If{$u$} \State \Call{Feedback}{$k,v,y/a$} \EndIf
    //%1   \State $e\gets g$ if $z\ge\lfloor B/2\rfloor$, else $0$
    //%1   \State \Call{Adjust}{$T_{\rm search},T_{\rm delta}+T_{\rm self},g,e$}
    //%1   \State \Call{Insert}{$x,F,d_x,k,g/a$}
    //%1   \State $A_x\gets[d_x=0\land\text{insertion succeeded}]$, $\delta_x\gets[d_x>0]$
    //%1   \State \Call{AdvanceRefresh}{$x$}
    //%1   \State Append offset, length, reference, depth, $R_x,U_x,A_x$ to the catalog
    //%1 \EndFor
    void process(const unsigned char* data, size_t n, Trace& trace) {
        const char* p = reinterpret_cast<const char*>(data);
        Record r{s.bytes, no_id, 0, 0, static_cast<uint16_t>(n)};
        ++s.blocks;
        s.bytes += n;
        auto start = Clock::now();
        const bool dup = duplicate(p, n);
        s.ns[Dedup] += since(start);
        if (dup) {
            // Hash hits have been checked against a previously validated chunk.
            if (c.verify) ++s.verified;
            return;
        }
        ++s.unique;
        s.unique_bytes += n;
        Features f;
        Match m;
        Signal x;
        if (!dedup_only) {
            start = Clock::now();
            f = extractor.extract(data, n, &valid_bins);
            if (!is_j) baseline.prepare(f, valid_bins);
            s.ns[Feature] += since(start);
            start = Clock::now();
            m = is_j ? index.search(f, budget.value(), c.prune) :
                       baseline.searchPrepared(oracle && records.size() % c.sample_stride == 0);
            x.search = since(start);
            s.ns[Search] += x.search;
            latency.push_back(x.search);
            s.checks += m.checks;
            s.pruned += m.pruned;
        }
        const auto payload = encode(p, n, m, f, x, r);
        if (is_j) {
            if (m.rank >= budget.value() / 2) x.deep = x.gain;
            budget.observe(x);
        }
        const auto inserted = s.index.inserted;
        if (!dedup_only) {
            start = Clock::now();
            if (is_j) index.insert(records.size(), f, r.depth, m.k, ratio(x.gain, n));
            else baseline.insertPrepared(records.size(), r.depth, m);
            s.ns[Insert] += since(start);
            s.index = is_j ? index.stats() : baseline.stats();
            s.peak_index = std::max(s.peak_index, s.index.estimated);
        }
        // The prototype evaluated insertion against the pre-feedback threshold.
        // Delay publication until the stored representation fixes the depth.
        if (adaptive) {
            baseline.ada().feedback(m, n, payload, r.ref != no_id);
            s.snapshot(baseline.ada());
        }
        r.inserted_depth0 = !r.depth && s.index.inserted > inserted;
        s.depth0_inserts += r.inserted_depth0;
        if (r.refreshed && !r.inserted_depth0) throw std::logic_error("unpublished refresh");
        // Count a final reference at exactly age W before settling the anchor.
        // The next decision sees only completed unique chunks, including this one.
        const Record* old = records.size() < c.window ? nullptr : &records[records.size() - c.window];
        if (old && old->refreshed) refresh_ctrl.settle(old->reuse_count);
        refresh_ctrl.advance(r.ref != no_id, r.inserted_depth0,
                             old && old->ref != no_id, old && old->inserted_depth0);
        records.push_back(r);
        s.depth_sum += r.depth;
        s.max_depth = std::max<uint64_t>(s.max_depth, r.depth);
        trace.add(x);
        if (s.unique % c.window == 0) {
            s.snapshot(refresh_ctrl);
            trace.emit(c, s, gf, is_j ? budget.value() : 0);
        }
    }

public:
    explicit Pipeline(const Config& cfg)
        : c(cfg), is_j(c.scheme == "bepro-j"), dedup_only(c.scheme == "dedup-lz4"),
          oracle(c.scheme == "gear-bestfit"), adaptive(c.scheme == "ada-bepro"),
          extractor(c), index(c), baseline(c), gf(c),
          budget(c), refresh_ctrl(c), base(max_len), trial(2 * max_len + 4096), delta(trial.size()),
          compressed(LZ4_compressBound(int(max_len))), restored(max_len) {
        if (!c.window || c.window > UINT32_MAX || !c.cal_period || !(c.lz4_alpha > 0 && c.lz4_alpha <= 1))
            throw std::invalid_argument("invalid window, calibration period or EWMA weight");
        if (adaptive) s.snapshot(baseline.ada());
    }

    const std::vector<Record>& catalog() const { return records; }
    const Admission& admission() const { return gf; }

    Stats run(const std::string& path) {
        if (fd != -1) throw std::logic_error("pipeline is single-use");
        if (!std::filesystem::is_regular_file(path)) throw std::runtime_error("expected a regular input file");
        if (!c.trace_csv.empty() && std::filesystem::exists(c.trace_csv) &&
            std::filesystem::equivalent(path, c.trace_csv))
            throw std::invalid_argument("trace would overwrite input");
        std::unique_ptr<FILE, decltype(&std::fclose)> file(std::fopen(path.c_str(), "rb"), &std::fclose);
        if (!file) throw std::runtime_error("cannot open input");
        fd = fileno(file.get());
        Trace trace(c);
        fastCDC_init();
        std::vector<unsigned char> buffer(1 << 20);
        const auto begin = Clock::now();
        size_t pos = 0, end = 0;
        while (true) {
            const auto start = Clock::now();
            if (end - pos < max_len && !std::feof(file.get())) {
                const size_t keep = end - pos;
                std::memmove(buffer.data(), buffer.data() + pos, keep);
                pos = 0;
                end = keep + std::fread(buffer.data() + keep, 1, buffer.size() - keep, file.get());
                if (std::ferror(file.get())) throw std::runtime_error("input read error");
            }
            if (pos == end) { s.ns[Chunk] += since(start); break; }
            const int len = normalized_chunking_64(buffer.data() + pos, int(std::min(max_len, end - pos)));
            if (len <= 0 || size_t(len) > end - pos) throw std::runtime_error("invalid FastCDC length");
            s.ns[Chunk] += since(start);
            process(buffer.data() + pos, size_t(len), trace);
            pos += size_t(len);
        }
        s.final_budget = is_j ? budget.value() : 0;
        if (!is_j) {
            s.baseline_buckets = baseline.bucketCount();
            s.baseline_longest = baseline.longestBucket();
        }
        s.snapshot(refresh_ctrl);
        trace.emit(c, s, gf, s.final_budget);
        trace.close();
        s.total_ns = since(begin);
        for (size_t k = 1; k <= c.features; ++k) s.probes += gf.band(k).probes;
        s.finish(latency);
        return s;
    }
};
}  // namespace journal
