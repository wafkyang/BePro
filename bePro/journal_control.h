#pragma once

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include "bePro/journal_types.h"

namespace journal {
inline double ratio(double x, double y) { return y ? x / y : 0; }

// The catalog supplies the expiring event and the reuse count of an anchor
// reaching maturity. This controller owns no per-block array or second window.
class RefreshController {
    enum class Mode { Off, Fixed, Amortized };
    Mode mode_ = Mode::Off;
    const double beta_, margin_;
    const size_t warm_, period_;
    size_t deltas_ = 0, anchors_ = 0;
    uint64_t mature_ = 0, suppressed_ = 0, probes_ = 0;
    double realized_ = 0, fresh_ = 0.15;

public:
    //%6 \Function{InitRefresh}{}
    //%6   \State Require $\beta\ge1$, $0\le m\le1$, $h>0$, $P_r>0$, valid mode
    //%6   \State $N_\Delta,N_A,H,r_m,c_r,p_r\gets0$, $f\gets0.15$
    //%6   \If{not BePro-J or $D_{\max}=0$ or (fixed and $m=0$)}
    //%6     \State $\mathrm{mode}\gets\mathrm{off}$
    //%6   \EndIf
    //%6 \EndFunction
    explicit RefreshController(const Config& c)
        : beta_(c.refresh_beta), margin_(c.refresh_margin),
          warm_(c.refresh_warm), period_(c.refresh_period) {
        if (c.refresh_mode != "amortized" && c.refresh_mode != "fixed" && c.refresh_mode != "off")
            throw std::invalid_argument("unknown refresh mode");
        if (!warm_ || !period_ || !std::isfinite(beta_) || beta_ < 1 || !(margin_ >= 0 && margin_ <= 1))
            throw std::invalid_argument("invalid refresh parameters");
        if (c.scheme != "bepro-j" || !c.max_chain_depth) return;
        if (c.refresh_mode == "amortized") mode_ = Mode::Amortized;
        if (c.refresh_mode == "fixed" && margin_ > 0) mode_ = Mode::Fixed;
    }
    const char* mode() const {
        return mode_ == Mode::Off ? "off" : (mode_ == Mode::Fixed ? "fixed" : "amortized");
    }
    bool enabled() const { return mode_ != Mode::Off; }
    //%6 \Function{Threshold}{$r$}
    //%6   \State \Return $\min(1,(\beta+rf)/(1+r))$
    //%6 \EndFunction
    //%6 \Function{Limits}{}
    //%6   \State $r_s\gets N_\Delta/\max(1,N_A)$
    //%6   \State $r_e\gets r_s$ if $H<h$, else $\min(r_s,r_m)$
    //%6   \If{off} \State \Return $(1,1)$ \EndIf
    //%6   \If{fixed} \State \Return $(1-m,1-m)$ \EndIf
    //%6   \State $\theta\gets$ \Call{Threshold}{$r_e$}, $\phi\gets$ \Call{Threshold}{$r_s$}
    //%6   \State \Return $(\theta,\phi)$
    //%6 \EndFunction
    static double threshold(double reuse, double fresh, double beta) {
        return std::min(1.0, (beta + reuse * fresh) / (1 + reuse));
    }
    double stream() const { return ratio(deltas_, std::max<size_t>(1, anchors_)); }
    double realized() const { return realized_; }
    double effective() const { return mature_ < warm_ ? stream() : std::min(stream(), realized()); }
    double fresh() const { return fresh_; }
    uint64_t matureCount() const { return mature_; }
    uint64_t probes() const { return probes_; }
    double theta() const {
        if (mode_ == Mode::Off) return 1;
        if (mode_ == Mode::Fixed) return 1 - margin_;
        return threshold(effective(), fresh_, beta_);
    }
    double fastLimit() const {
        // A suppressed opportunity still needs a real L for the probe counter.
        return mode_ == Mode::Amortized ? threshold(stream(), fresh_, beta_) : theta();
    }
    //%6 \Function{Opportunity}{$d,L,\phi$}
    //%6   \If{$d\notin(0,L)$} \State \Return false \EndIf
    //%6   \If{fixed} \State \Return $(L-d)/L<m$ \EndIf
    //%6   \State \Return $d/L>\phi$
    //%6 \EndFunction
    bool opportunity(double d, double l) const {
        if (!(d > 0 && d < l)) return false;
        // Subtract integer costs before division to preserve fixed-margin ties.
        if (mode_ == Mode::Fixed) return (l - d) / l < margin_;
        return d / l > fastLimit();
    }
    //%6 \Function{ShouldRefresh}{$d,L,\theta,\phi$}
    //%6   \If{not \Call{Opportunity}{$d,L,\phi$}} \State \Return false \EndIf
    //%6   \If{fixed or $d/L>\theta$} \State \Return true \EndIf
    //%6   \State $c_r\gets c_r+1$
    //%6   \If{$c_r\bmod P_r\ne0$} \State \Return false \EndIf
    //%6   \State $p_r\gets p_r+1$, \Return true
    //%6 \EndFunction
    bool shouldRefresh(double d, double l = 1) {
        if (!opportunity(d, l)) return false;
        if (mode_ == Mode::Fixed || d / l > theta()) return true;
        if (++suppressed_ % period_) return false;
        ++probes_;
        return true;
    }
    //%6 \Function{AdvanceRefresh}{$x$}
    //%6   \State Require $R_x\Rightarrow A_x$. Let $i=x-W$ with zero flags for $i<0$
    //%6   \If{$R_i$}
    //%6     \State $H\gets H+1$, $r_m\gets r_m+(U_i-r_m)/\min(H,h)$
    //%6   \EndIf
    //%6   \State $N_\Delta\gets N_\Delta+\delta_x-\delta_i$, $N_A\gets N_A+A_x-A_i$
    //%6 \EndFunction
    void advance(bool delta, bool inserted_depth0, bool old_delta, bool old_depth0) {
        deltas_ += delta;
        deltas_ -= old_delta;
        anchors_ += inserted_depth0;
        anchors_ -= old_depth0;
    }
    void settle(size_t uses) {
        ++mature_;
        realized_ += (double(uses) - realized_) / std::min<uint64_t>(mature_, warm_);
    }
    // A late hit adds evidence now, without counting a new mature anchor.
    // It decays along with all previous evidence at the next settlement.
    //%6 \Function{SelectedDelta}{$x,b,v,d,L$}
    //%6   \State $Y\gets[x-b\le W]$
    //%6   \If{$R_b$}
    //%6     \State Count a direct reuse of a refreshed anchor
    //%6     \If{$Y$} \State $U_b\gets U_b+1$
    //%6     \Else \State Require $H>0$, $r_m\gets r_m+1/\min(H,h)$ \EndIf
    //%6   \EndIf
    //%6   \If{$v\land(Y\lor R_b)$}
    //%6     \State $q\gets d/L$, $w\gets0.5$ if $q<f$, else $0.1$
    //%6     \State $f\gets\min(0.80,\max(0.02,f+w(q-f)))$
    //%6   \EndIf
    //%6 \EndFunction
    void lateReuse() {
        if (!mature_) throw std::logic_error("late reuse without a mature anchor");
        realized_ += 1.0 / std::min<uint64_t>(mature_, warm_);
    }
    void sample(double q) {
        // Mandatory comparisons oversample large deltas. Favor low-drift
        // observations without inferring L for any unpaired delta.
        const double weight = q < fresh_ ? 0.5 : 0.1;
        fresh_ = std::clamp(fresh_ + weight * (q - fresh_), 0.02, 0.80);
    }
};

struct Band {
    double mu = 0, p = 0;
    uint64_t n = 0, hits = 0, closed_hits = 0, probes = 0, unpaired = 0;
    size_t rewarm = 0;
};

class Admission {
    Config c_;
    std::vector<Band> bands_;
public:
    explicit Admission(const Config& c) : c_(c), bands_(c.features + 1) {}
    const Band& band(size_t k) const { return bands_.at(k); }
    //%3 \Function{Admit}{$k$}
    //%3   \If{$k=0$} \State \Return false \EndIf
    //%3   \State Increment hits in band $k$
    //%3   \If{gate disabled or $n_k<n_{\rm warm}$ or $\mu_k\ge\tau$ or $w_k>0$}
    //%3     \State \Return true
    //%3   \EndIf
    //%3   \State $c_k\gets c_k+1$
    //%3   \If{$c_k\bmod P\ne0$} \State \Return false \EndIf
    //%3   \State Increment probes in band $k$ and \Return true
    //%3 \EndFunction
    bool admit(size_t k) {
        if (!k) return false;
        auto& b = bands_.at(k);
        ++b.hits;
        if (!c_.adaptive_gf || b.n < c_.warm || b.mu >= c_.tau || b.rewarm) return true;
        if (++b.closed_hits % c_.probe_period) return false;
        ++b.probes;
        return true;
    }
    //%3 \Function{Feedback}{$k,v,y$}
    //%3   \If{$v$}
    //%3     \State $a\gets 1$ if $n_k=0$, else $\alpha$
    //%3     \State $\mu_k\gets\mu_k+a(y-\mu_k)$
    //%3     \State $p_k\gets p_k+a(\mathbf{1}_{y>0}-p_k)$
    //%3     \State $n_k\gets n_k+1$, $w_k\gets\max(0,w_k-1)$
    //%3     \If{$\mu_k\ge\tau$} \State $c_k\gets0$ \EndIf
    //%3   \Else
    //%3     \State Count an unpaired attempt
    //%3     \If{$w_k>0$} \State $w_k\gets w_k-1$
    //%3     \ElsIf{$n_k\ge n_{\rm warm}\land\mu_k<\tau$} \State $w_k\gets n_{\rm warm}$
    //%3     \EndIf
    //%3   \EndIf
    //%3 \EndFunction
    void observe(size_t k, double gain) {
        auto& b = bands_.at(k);
        const double weight = b.n ? c_.alpha : 1.0;
        b.mu += weight * (gain - b.mu);
        b.p += weight * ((gain > 0 ? 1.0 : 0.0) - b.p);
        ++b.n;
        if (b.rewarm) --b.rewarm;
        if (b.mu >= c_.tau) b.closed_hits = 0;
    }
    // A short delta reveals no LZ4 size. Reopen a closed band provisionally
    // after such a probe, but never invent an observation for either EWMA.
    void unpaired(size_t k) {
        auto& b = bands_.at(k);
        ++b.unpaired;
        if (b.rewarm) --b.rewarm;
        else if (b.n >= c_.warm && b.mu < c_.tau) b.rewarm = c_.warm;
    }
};

struct Signal {
    uint64_t search = 0, encode = 0, gain = 0, deep = 0;
    double rho() const { return ratio(search, search + encode); }
    double eta() const { return ratio(deep, gain); }
    void add(const Signal& s) {
        search += s.search; encode += s.encode; gain += s.gain; deep += s.deep;
    }
    void remove(const Signal& s) {
        search -= s.search; encode -= s.encode; gain -= s.gain; deep -= s.deep;
    }
};

class Budget {
    Config c_;
    size_t value_, seen_ = 0;
    std::vector<Signal> history_;
    Signal sum_;
public:
    explicit Budget(const Config& c) : c_(c), value_(c.budget), history_(c.window) {}
    size_t value() const { return value_; }
    const Signal& signal() const { return sum_; }
    //%4 \Function{Adjust}{$s,t,g,e$}
    //%4   \State Append $(s,t,g,e)$ to a ring of $W$ observations, replacing the oldest when full
    //%4   \State $i\gets i+1$, $H\gets\max(1,\lfloor W/2\rfloor)$
    //%4   \If{controller disabled or $i<W$ or $(i-W)\bmod H\ne0$} \State \Return \EndIf
    //%4   \State $\rho\gets\sum s/\sum(s+t)$, $\eta\gets\sum e/\sum g$ (zero for empty denominators)
    //%4   \If{$\rho>\rho_{\rm high}$} \State $B\gets\max(B_{\min},\lfloor3B/4\rfloor)$
    //%4   \ElsIf{$\rho<\rho_{\rm low}\land\eta>\eta_{\rm expand}$}
    //%4     \State $B\gets\min(B_{\max},B+\lceil B/4\rceil)$
    //%4   \EndIf
    //%4 \EndFunction
    void observe(Signal s) {
        Signal& old = history_[seen_ % c_.window];
        sum_.remove(old);
        old = s;
        sum_.add(s);
        ++seen_;
        const size_t hop = std::max<size_t>(1, c_.window / 2);
        if (!c_.budget_ctrl || seen_ < c_.window || (seen_ - c_.window) % hop) return;
        if (sum_.rho() > c_.rho_high)
            value_ = std::max(c_.budget_min, value_ * 3 / 4);
        else if (sum_.rho() < c_.rho_low && sum_.eta() > c_.eta_expand)
            value_ = std::min(c_.budget_max, value_ + (value_ + 3) / 4);
    }
};
}  // namespace journal
