#ifndef STEERSMT_PAPER_TIMEOUT_GATE_H
#define STEERSMT_PAPER_TIMEOUT_GATE_H

#include <algorithm>
#include <array>
#include <cstdint>

namespace cvc5 { namespace internal { namespace prop { namespace paper_gate {

struct Evidence {
  bool fresh = false, ready = false, eligible = false;
  uint64_t origin_ns = 0, end_ns = 0, observed_ns = 0;
  uint64_t conflicts_total = 0, reference_conflicts = 0, recent_conflicts = 0;
  uint64_t restarts_total = 0;
  uint32_t recent_max_level = 0, current_level = 0;
};

// One monitor per continuous native search context. All inputs share the same
// CLOCK_MONOTONIC clock. Instrument decisions and backtracks at the true level
// transition. Query/stage replacement must construct or reset the monitor.
class Monitor {
 public:
  void reset(uint64_t now_ns) {
    bins_ = {};
    origin_ = last_ = now_ns;
    second_ = last_emitted_ = conflicts_ = restarts_ = 0;
    level_ = 0;
    valid_ = true;
  }

  void onConflict(uint64_t now_ns) {
    if (advance(now_ns)) {
      ++current().conflicts;
      ++conflicts_;
    }
  }

  void onRestart(uint64_t now_ns) {
    if (advance(now_ns)) {
      ++current().restarts;
      ++restarts_;
    }
  }

  void onDecisionLevel(uint64_t now_ns, uint32_t level) {
    if (advance(now_ns)) {
      level_ = level;
      current().peak = std::max(current().peak, level);
    }
  }

  Evidence evaluate(uint64_t now_ns, uint32_t current_level) {
    Evidence e;
    if (!advance(now_ns)) return e;
    if (level_ != current_level) {
      valid_ = false;  // A missed level change invalidates the window high water.
      return e;
    }
    if (second_ < 20 || second_ == last_emitted_) return e;
    last_emitted_ = second_;
    e.fresh = e.ready = true;
    e.origin_ns = origin_;
    e.observed_ns = now_ns;
    e.current_level = current_level;
    e.end_ns = origin_ + second_ * kSecondNs;
    e.conflicts_total = conflicts_ - current().conflicts;
    e.restarts_total = restarts_ - current().restarts;
    for (unsigned age = 1; age <= 20; ++age) {
      const Bin& bin = bins_[(second_ - age) % bins_.size()];
      if (age <= 10) {
        e.recent_conflicts += bin.conflicts;
        e.recent_max_level = std::max(e.recent_max_level, bin.peak);
      } else {
        e.reference_conflicts += bin.conflicts;
      }
    }
    e.eligible = passes(e, 2);
    return e;
  }

  // Both windows are ten wall seconds. Integer comparison implements strict
  // r_recent < r_reference / divisor, including odd and zero reference counts.
  // One recent conflict and one restart are explicit pilot minima where the
  // cvc5 paper text gives no numerical maturity threshold.
  static bool passes(const Evidence& e, unsigned divisor) {
    return e.ready && divisor > 0 && e.conflicts_total >= 10000 &&
           e.restarts_total >= 1 && e.recent_max_level <= 5000 && e.current_level <= 5000 &&
           e.recent_conflicts >= 1 && e.reference_conflicts > 0 &&
           e.recent_conflicts <= (e.reference_conflicts - 1) / divisor;
  }

 private:
  struct Bin {
    uint64_t conflicts = 0, restarts = 0;
    uint32_t peak = 0;
  };
  static constexpr uint64_t kSecondNs = 1000000000ULL;
  std::array<Bin, 21> bins_{};
  uint64_t origin_ = 0, last_ = 0, second_ = 0, last_emitted_ = 0;
  uint64_t conflicts_ = 0, restarts_ = 0;
  uint32_t level_ = 0;
  bool valid_ = false;
  Bin& current() { return bins_[second_ % bins_.size()]; }

  bool advance(uint64_t t) {
    if (!valid_ || t < last_) {
      valid_ = false;
      return false;
    }
    const uint64_t next = (t - origin_) / kSecondNs;
    if (next != second_) {
      current().peak = std::max(current().peak, level_);
      // Stable levels persist in every intervening second, even if no callbacks
      // arrive. Only the 20 completed bins and the current bin can be queried.
      const uint64_t keep = std::min<uint64_t>(next-second_, bins_.size());
      for (uint64_t i = next-keep+1; i <= next; ++i) {
        Bin& bin = bins_[i % bins_.size()];
        bin = {};
        bin.peak = (i == next && (t-origin_) % kSecondNs == 0) ? 0 : level_;
      }
      second_ = next;
    }
    if (t > origin_ + second_ * kSecondNs) {
      current().peak = std::max(current().peak, level_);
    }
    last_ = t;
    return true;
  }
};

}}}}  // namespace cvc5::internal::prop::paper_gate
#endif
