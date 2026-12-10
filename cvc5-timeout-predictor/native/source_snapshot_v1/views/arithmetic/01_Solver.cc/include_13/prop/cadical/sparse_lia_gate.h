// v9 sparse observation history policy. No I/O, mutation, HTTP, or shared claim.
// The caller must route original QF_LIA only and retain the existing one-shot CAS.
// Include path must select the frozen v4 SearchSample definition.
#ifndef STEERSMT_SPARSE_LIA_V2_H
#define STEERSMT_SPARSE_LIA_V2_H

#include "stall_gate.h"
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace steersmt {

// Only these two pre-existing absolute thresholds are configurable in v11.
// The native caller validates finite integer bounds before enabling guidance.
struct SparseLiaConfig {
  uint64_t max_total_conflicts_exclusive = 32;
  uint64_t max_interval_decision_delta = 4;
};

struct SparseLiaObservation {
  SearchSample sample;
  uint64_t pid = 0;
  std::optional<uint64_t> context;
  bool epoch_present = true;
  std::optional<int64_t> strategy_id;
  std::string stage_budget_kind;
  bool original_lia = false;
  bool native_lia = false;
  // Typed native-input validity; not a requirement that production mode=shadow.
  // The offline JSON adapter separately enforces the frozen shadow-only schema.
  bool admitted_native_sample = false;
  bool native_available = false;
  bool safe_point = false;
  std::optional<uint64_t> usable_atoms;
  std::optional<double> query_elapsed_s;
  std::optional<double> global_remaining_s;
  std::optional<double> stage_remaining_s;
  std::optional<double> effective_remaining_s;
};

struct SparseLiaEndpoint {
  uint64_t monotonic_ns = 0;
  uint64_t process_cpu_ns = 0;
  uint64_t conflicts = 0;
  uint64_t decisions = 0;
  uint64_t usable_atoms = 0;
  double query_elapsed_s = 0;
  double effective_remaining_s = 0;
};

struct SparseLiaInterval {
  SparseLiaEndpoint from, to;
  double actual_cpu_delta_s = 0, actual_wall_delta_s = 0;
  uint64_t actual_conflict_delta = 0, actual_decision_delta = 0;
};

struct SparseLiaDecision {
  bool applicable = false;
  bool eligible = false;
  std::vector<std::string> reasons;
  std::array<SparseLiaInterval, 2> intervals;
};

// Default predicate is unchanged; v9 valid-unsafe history policy is retained.
// Only safe samples may create anchors, complete intervals, or become eligible.
// No trail hash/size or current decision level is read.
class SparseLiaGate {
  using Identity = std::tuple<std::optional<uint64_t>, std::optional<uint64_t>,
                              std::optional<int64_t>, std::string>;
  struct History {
    SparseLiaEndpoint anchor, previous;
    std::array<SparseLiaInterval, 2> intervals;
    unsigned segment_count = 0;
  };
  struct Process {
    std::optional<Identity> identity;
    std::optional<History> history;
  };
  const SparseLiaConfig d_config;
  std::map<uint64_t, Process> d_processes;

  static bool finite(const std::optional<double>& value) {
    return value.has_value() && std::isfinite(*value);
  }
  static SparseLiaEndpoint endpoint(const SparseLiaObservation& o) {
    return {o.sample.monotonic_ns, *o.sample.process_cpu_ns,
            *o.sample.conflicts, *o.sample.decisions, *o.usable_atoms,
            *o.query_elapsed_s, *o.effective_remaining_s};
  }
  static History anchored(const SparseLiaEndpoint& e) {
    History h;
    h.anchor = h.previous = e;
    return h;
  }

 public:
  explicit SparseLiaGate(SparseLiaConfig config = {}) : d_config(config) {}
  void clear() { d_processes.clear(); }
  // Inactive frontend/query transitions must not retain a resumable anchor.
  void invalidate(uint64_t pid) { d_processes.erase(pid); }

  SparseLiaDecision observe(const SparseLiaObservation& o,
                            uint64_t maxIntervalConflicts = 1) {
    SparseLiaDecision out;
    if (!o.original_lia) {
      invalidate(o.pid);
      return out;
    }
    out.applicable = true;
    auto& process = d_processes[o.pid];
    const Identity identity{o.context,
                            o.epoch_present ? std::optional<uint64_t>(o.sample.epoch)
                                            : std::nullopt,
                            o.strategy_id, o.stage_budget_kind};
    const auto reset = [&](const char* reason) {
      process.history.reset();
      out.reasons.emplace_back(reason);
    };
    if (!process.identity || *process.identity != identity) {
      if (process.identity) reset("observed_context_epoch_or_stage_switch");
      process.identity = identity;
    }
    if (!o.admitted_native_sample || !o.native_lia) {
      reset("not_frozen_shadow_native_lia");
      return out;
    }
    if (!o.native_available || !o.context || !o.epoch_present
        || !o.sample.process_cpu_ns || !o.sample.conflicts
        || !o.sample.decisions || !o.usable_atoms) {
      reset("missing_or_invalid_real_signal");
      return out;
    }
    if (!*o.usable_atoms) {
      reset("no_usable_atoms");
      return out;
    }
    if (!finite(o.query_elapsed_s) || *o.query_elapsed_s < 120.0) {
      reset("warmup");
      return out;
    }
    if (*o.sample.conflicts >= d_config.max_total_conflicts_exclusive) {
      reset("outside_sparse_conflict_regime");
      return out;
    }
    std::optional<double> expected;
    if (finite(o.global_remaining_s) && *o.global_remaining_s >= 0) {
      if (o.stage_budget_kind == "finite" && finite(o.stage_remaining_s)
          && *o.stage_remaining_s >= 0)
        expected = std::min(*o.global_remaining_s, *o.stage_remaining_s);
      else if (o.stage_budget_kind == "unbounded" && !o.stage_remaining_s)
        expected = o.global_remaining_s;
    }
    if (!finite(o.effective_remaining_s) || !finite(expected)
        || std::fabs(*o.effective_remaining_s - *expected) > .01
        || *o.effective_remaining_s < 90.0) {
      reset("unknown_invalid_or_insufficient_budget");
      return out;
    }
    const auto e = endpoint(o);
    if (!process.history) {
      if (!o.safe_point) {
        out.reasons.emplace_back("unsafe_no_safe_anchor");
        return out;
      }
      process.history = anchored(e);
      out.reasons.emplace_back("anchor");
      return out;
    }
    auto& h = *process.history;
    const auto& previous = h.previous;
    if (e.monotonic_ns <= previous.monotonic_ns
        || e.process_cpu_ns < previous.process_cpu_ns
        || e.conflicts < previous.conflicts || e.decisions < previous.decisions) {
      reset("clock_or_counter_regression");
      return out;
    }
    h.previous = e;
    const uint64_t dc = e.conflicts - h.anchor.conflicts;
    const uint64_t dd = e.decisions - h.anchor.decisions;
    // Subtract as uint64_t BEFORE conversion. This preserves endpoints above2^53.
    const uint64_t cpu_ns = e.process_cpu_ns - h.anchor.process_cpu_ns;
    const uint64_t wall_ns = e.monotonic_ns - h.anchor.monotonic_ns;
    if (dc > maxIntervalConflicts || dd > d_config.max_interval_decision_delta) {
      reset("observed_increment_exceeds_limit");
      if (o.safe_point) process.history = anchored(e);
      return out;
    }
    // Observation validity and monotonicity have already been checked.
    // Preserve the prior safe anchor, but do not advance a segment here.
    if (!o.safe_point) {
      out.reasons.emplace_back("unsafe_history_preserved");
      return out;
    }
    if (cpu_ns < 10000000000ULL || wall_ns < 10000000000ULL) {
      out.reasons.emplace_back("not_enough_actual_cpu_and_wall_yet");
      return out;
    }
    SparseLiaInterval interval{h.anchor, e, cpu_ns / 1e9, wall_ns / 1e9, dc, dd};
    if (h.segment_count < 2) h.intervals[h.segment_count++] = interval;
    else {
      h.intervals[0] = h.intervals[1];
      h.intervals[1] = interval;
    }
    h.anchor = e;
    out.reasons.emplace_back("passing_real_interval");
    if (h.segment_count == 2) {
      out.eligible = true;
      out.intervals = h.intervals;
    }
    return out;
  }
};
} // namespace steersmt
#endif
