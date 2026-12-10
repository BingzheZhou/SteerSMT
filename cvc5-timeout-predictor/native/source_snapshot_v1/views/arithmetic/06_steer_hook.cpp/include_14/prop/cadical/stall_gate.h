// Standalone search-stall detector. No solver mutation, threads, I/O, or HTTP.
// All counters must be genuine cumulative counters of the named solver epoch.
#ifndef STEERSMT_DYNAMIC_STALL_GATE_H
#define STEERSMT_DYNAMIC_STALL_GATE_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>

namespace steersmt {

struct StallConfig {
  // Preliminary engineering preset; not a result-tuned or validated optimum.
  double window_s = 10.0;
  double sample_period_s = 0.25;
  double max_sample_gap_s = 2.0;
  double warmup_s = 30.0;
  uint64_t min_reference_conflicts = 32;
  double conflict_rate_ratio = 0.25;
  double decision_rate_ratio = 0.25;
  double repeated_trail_fraction = 0.8;
  unsigned min_trail_samples = 8;
  double request_timeout_s = 30.0;
  double min_branch_budget_s = 60.0;
  // CPU normalization rejects load-induced wall-rate drops. No fallback to
  // wall rate when CPU samples are missing; report missing instead.
  bool require_cpu_time = true;
};

// Pure configuration validity only: no history/container construction.
inline bool validStallConfig(const StallConfig& config) noexcept {
  const auto finite = [](double v) { return std::isfinite(v); };
  return !(!finite(config.window_s) || config.window_s <= 0
        || !finite(config.sample_period_s) || config.sample_period_s <= 0
        || !finite(config.max_sample_gap_s)
        || config.max_sample_gap_s < config.sample_period_s
        || config.max_sample_gap_s >= config.window_s
        || !finite(config.warmup_s) || config.warmup_s < 0
        || !config.min_reference_conflicts
        || !finite(config.conflict_rate_ratio)
        || config.conflict_rate_ratio <= 0 || config.conflict_rate_ratio >= 1
        || !finite(config.decision_rate_ratio)
        || config.decision_rate_ratio <= 0 || config.decision_rate_ratio >= 1
        || !finite(config.repeated_trail_fraction)
        || config.repeated_trail_fraction <= 0
        || config.repeated_trail_fraction > 1 || config.min_trail_samples < 2
        || !finite(config.request_timeout_s) || config.request_timeout_s < 0
        || !finite(config.min_branch_budget_s) || config.min_branch_budget_s < 0);
}

struct SearchSample {
  uint64_t monotonic_ns = 0;
  uint64_t epoch = 0;  // Must change on solver/portfolio-stage reconstruction.
  std::optional<uint64_t> process_cpu_ns;
  std::optional<uint64_t> conflicts;
  std::optional<uint64_t> decisions;
  std::optional<uint64_t> restarts;
  std::optional<uint64_t> propagations;
  // Observed assignment trail, not silently described as the full SAT trail.
  std::optional<uint64_t> observed_trail_hash;
  std::optional<uint64_t> observed_trail_size;
};

struct WindowRates {
  double wall_s = 0;
  std::optional<double> cpu_s;
  uint64_t conflicts = 0;
  std::optional<uint64_t> decisions;
  std::optional<uint64_t> restarts;
  std::optional<uint64_t> propagations;
  double conflicts_per_wall_s = 0;
  double conflicts_per_clock_s = 0;  // CPU if configured, otherwise wall.
  std::optional<double> decisions_per_clock_s;
  std::optional<double> repeated_trail_fraction;
  unsigned trail_samples = 0;
};

struct StallDecision {
  bool eligible = false;
  std::string reason;
  // Earliest/reference window, followed by two sustained low-rate windows.
  std::array<WindowRates, 3> windows;
  bool rates_available = false;
  std::array<std::optional<double>, 2> conflict_ratios;
  std::array<std::optional<double>, 2> decision_ratios;
  bool used_cpu_clock = false;
};

class StallGate {
 public:
  explicit StallGate(StallConfig config = {}) : d_config(config) {
    if (!validStallConfig(config))
      throw std::invalid_argument("invalid stall gate configuration");
  }

  // Return a diagnostic for skipped/reset input. Sampling does not trigger a
  // request. The host must separately acquire a process-shared one-shot guard.
  std::string observe(const SearchSample& s) {
    if (d_samples.empty()) {
      d_samples.push_back(s);
      return "first_sample";
    }
    const auto& p = d_samples.back();
    if (s.epoch != p.epoch) {
      d_samples.clear();
      d_samples.push_back(s);
      return "epoch_reset";
    }
    if (s.monotonic_ns <= p.monotonic_ns) return "nonmonotonic_sample_rejected";
    if (decreased(p.conflicts, s.conflicts)
        || decreased(p.decisions, s.decisions)
        || decreased(p.restarts, s.restarts)
        || decreased(p.propagations, s.propagations)
        || decreased(p.process_cpu_ns, s.process_cpu_ns)) {
      d_samples.clear();
      d_samples.push_back(s);
      return "counter_reset";
    }
    if (seconds(s.monotonic_ns - p.monotonic_ns) < d_config.sample_period_s)
      return "sample_throttled";
    d_samples.push_back(s);
    // Time-based retention. Preserve the sample preceding the oldest boundary;
    // no conflict-event ring cap that can make a threshold unreachable.
    const double retention = 3 * d_config.window_s + d_config.max_sample_gap_s;
    while (d_samples.size() > 2
           && seconds(s.monotonic_ns - d_samples[1].monotonic_ns) > retention)
      d_samples.pop_front();
    return "sample_recorded";
  }

  StallDecision evaluate(uint64_t now_ns, double query_elapsed_s,
                         double remaining_s, bool safe_point,
                         bool has_usable_atoms, bool globally_attempted) const {
    StallDecision out;
    auto reject = [&](const char* reason) {
      out.reason = reason;
      return out;
    };
    if (globally_attempted) return reject("already_attempted");
    if (!std::isfinite(query_elapsed_s) || query_elapsed_s < 0
        || !std::isfinite(remaining_s) || remaining_s < 0)
      return reject("invalid_budget_clock");
    if (remaining_s < d_config.request_timeout_s + d_config.min_branch_budget_s)
      return reject("insufficient_remaining_budget");
    if (!safe_point) return reject("unsafe_point");
    if (!has_usable_atoms) return reject("no_usable_atoms");
    if (query_elapsed_s < d_config.warmup_s) return reject("query_warmup");
    if (d_samples.empty()) return reject("missing_samples");
    const uint64_t end = d_samples.back().monotonic_ns;
    if (now_ns < end) return reject("nonmonotonic_evaluation");
    if (seconds(now_ns - end) > d_config.max_sample_gap_s)
      return reject("stale_samples");
    if (seconds(end - d_samples.front().monotonic_ns) < 3 * d_config.window_s)
      return reject("epoch_window_warmup");

    std::array<size_t, 4> edges{};
    edges[3] = d_samples.size() - 1;
    for (size_t b = 0; b < 3; ++b) {
      const uint64_t offset = uint64_t((3 - b) * d_config.window_s * 1e9);
      if (end < offset) return reject("epoch_window_warmup");
      const uint64_t target = end - offset;
      auto i = std::upper_bound(d_samples.begin(), d_samples.end(), target,
          [](uint64_t t, const SearchSample& s) { return t < s.monotonic_ns; });
      if (i == d_samples.begin()) return reject("epoch_window_warmup");
      --i;
      if (seconds(target - i->monotonic_ns) > d_config.max_sample_gap_s)
        return reject("window_boundary_gap");
      edges[b] = size_t(i - d_samples.begin());
    }
    for (size_t i = edges[0]; i <= edges[3]; ++i) {
      const auto& s = d_samples[i];
      if (!s.conflicts) return reject("missing_conflicts");
      if (d_config.require_cpu_time && !s.process_cpu_ns)
        return reject("missing_cpu_clock");
      if (i > edges[0]
          && seconds(s.monotonic_ns - d_samples[i-1].monotonic_ns)
             > d_config.max_sample_gap_s)
        return reject("sample_gap");
    }
    for (size_t w = 0; w < 3; ++w) {
      auto& rate = out.windows[w];
      const auto& a = d_samples[edges[w]];
      const auto& b = d_samples[edges[w + 1]];
      rate.wall_s = seconds(b.monotonic_ns - a.monotonic_ns);
      if (rate.wall_s <= 0) return reject("empty_window");
      rate.conflicts = *b.conflicts - *a.conflicts;
      rate.decisions = delta(a.decisions, b.decisions);
      rate.restarts = delta(a.restarts, b.restarts);
      rate.propagations = delta(a.propagations, b.propagations);
      const auto cpu = delta(a.process_cpu_ns, b.process_cpu_ns);
      if (cpu) rate.cpu_s = seconds(*cpu);
      const double clock = d_config.require_cpu_time ? *rate.cpu_s : rate.wall_s;
      if (clock <= 0) return reject("no_execution_in_window");
      rate.conflicts_per_wall_s = rate.conflicts / rate.wall_s;
      rate.conflicts_per_clock_s = rate.conflicts / clock;
      if (rate.decisions) rate.decisions_per_clock_s = *rate.decisions / clock;
      std::unordered_map<uint64_t, unsigned> fingerprints;
      unsigned most = 0;
      bool missing_decisions = false, missing_trail = false;
      // One sample belongs to one window; its left boundary belongs to the
      // preceding window. Empty observed trails are not repeated-search proof.
      for (size_t i = edges[w] + 1; i <= edges[w+1]; ++i) {
        const auto& s = d_samples[i];
        missing_decisions |= !s.decisions.has_value();
        if (!s.observed_trail_hash || !s.observed_trail_size) {
          missing_trail = true;
          continue;
        }
        if (*s.observed_trail_size == 0) continue;
        ++rate.trail_samples;
        most = std::max(most, ++fingerprints[*s.observed_trail_hash]);
      }
      if (missing_decisions) {
        rate.decisions.reset();
        rate.decisions_per_clock_s.reset();
      }
      if (!missing_trail && rate.trail_samples >= d_config.min_trail_samples)
        rate.repeated_trail_fraction = double(most) / rate.trail_samples;
    }
    out.rates_available = true;
    out.used_cpu_clock = d_config.require_cpu_time;
    const auto& reference = out.windows[0];
    if (reference.conflicts < d_config.min_reference_conflicts)
      return reject("insufficient_reference_conflicts");
    bool all_secondary = true;
    for (size_t w = 1; w < 3; ++w) {
      const auto& r = out.windows[w];
      out.conflict_ratios[w-1] = r.conflicts_per_clock_s
          / reference.conflicts_per_clock_s;
      if (*out.conflict_ratios[w-1] > d_config.conflict_rate_ratio)
        return reject("no_sustained_conflict_rate_drop");
      bool low_decisions = false;
      if (reference.decisions_per_clock_s && *reference.decisions_per_clock_s > 0
          && r.decisions_per_clock_s) {
        out.decision_ratios[w-1] = *r.decisions_per_clock_s
            / *reference.decisions_per_clock_s;
        low_decisions = *out.decision_ratios[w-1] <= d_config.decision_rate_ratio;
      }
      const bool repeated = r.repeated_trail_fraction
          && *r.repeated_trail_fraction >= d_config.repeated_trail_fraction;
      all_secondary &= low_decisions || repeated;
    }
    if (!all_secondary) return reject("no_supported_secondary_stall_signal");
    out.eligible = true;
    out.reason = "sustained_rate_drop_with_low_exploration_or_repeated_trail";
    return out;
  }

  size_t sample_count() const { return d_samples.size(); }

 private:
  static double seconds(uint64_t ns) { return double(ns) / 1e9; }
  static bool decreased(std::optional<uint64_t> a, std::optional<uint64_t> b) {
    return a && b && *b < *a;
  }
  static std::optional<uint64_t> delta(std::optional<uint64_t> a,
                                      std::optional<uint64_t> b) {
    if (!a || !b || *b < *a) return std::nullopt;
    return *b - *a;
  }
  StallConfig d_config;
  std::deque<SearchSample> d_samples;
};
}  // namespace steersmt
#endif
