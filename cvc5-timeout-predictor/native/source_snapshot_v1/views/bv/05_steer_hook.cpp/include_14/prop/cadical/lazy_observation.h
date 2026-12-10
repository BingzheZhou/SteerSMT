// Observation admission only. Does not alter gate thresholds or native search.
#ifndef STEERSMT_LAZY_OBSERVATION_V15_H
#define STEERSMT_LAZY_OBSERVATION_V15_H

#include "stall_gate.h"
#include <algorithm>
#include <cmath>

namespace steersmt {
inline double expensiveObservationStartSeconds(const StallConfig& config) {
  // Preserve the sample preceding all three rate windows at the first possible
  // warmup admission. Earlier samples cannot belong to a retained gate window.
  return std::max(0.0, config.warmup_s - 3.0 * config.window_s
                          - config.max_sample_gap_s);
}

// nullptr means collect. Short reason strings avoid a heap allocation when a
// native callback returns a throttled/deferred StallDecision many times.
// Existing v12 finished/shared-claim policy remains a separate caller guard.
inline const char* deferExpensiveObservation(bool local_pending,
                                            double query_elapsed_s,
                                            double effective_remaining_s,
                                            const StallConfig& config) {
  // Preserve the pending owner's existing observation/response lifecycle,
  // including a response that can still use the smaller branch-only budget.
  if (local_pending) return nullptr;
  if (!std::isfinite(query_elapsed_s) || query_elapsed_s < 0
      || !std::isfinite(effective_remaining_s) || effective_remaining_s < 0)
    return "invalid_clock";
  if (effective_remaining_s < config.request_timeout_s
                                  + config.min_branch_budget_s)
    return "no_call_budget";
  if (query_elapsed_s < expensiveObservationStartSeconds(config))
    return "pre_history";
  return nullptr;
}

inline constexpr uint64_t minisatCheapPollPeriodNs() { return 250000000ULL; }

// A cheap callback timestamp is distinct from the last actual SearchSample.
// Bound the interval by both the real sample due-time and admission boundaries.
inline uint64_t minisatCheapPollUntilNs(uint64_t now_ns,
                                      uint64_t actual_sample_ns,
                                      double query_elapsed_s,
                                      double effective_remaining_s,
                                      const StallConfig& config) {
  if (!std::isfinite(query_elapsed_s) || query_elapsed_s < 0
      || !std::isfinite(effective_remaining_s) || effective_remaining_s < 0
      || actual_sample_ns > now_ns
      || now_ns > UINT64_MAX-minisatCheapPollPeriodNs()) return now_ns;
  uint64_t until=now_ns+minisatCheapPollPeriodNs();
  if (actual_sample_ns && actual_sample_ns <= UINT64_MAX-minisatCheapPollPeriodNs()
      && actual_sample_ns+minisatCheapPollPeriodNs()>now_ns)
    until=std::min(until,actual_sample_ns+minisatCheapPollPeriodNs());
  const auto shorten=[&](double seconds) {
    if (seconds>=0 && seconds<=double(minisatCheapPollPeriodNs())/1e9)
      until=std::min(until,now_ns+uint64_t(seconds*1e9));
  };
  const double start=expensiveObservationStartSeconds(config);
  if (query_elapsed_s<start) shorten(start-query_elapsed_s);
  const double required=config.request_timeout_s+config.min_branch_budget_s;
  if (effective_remaining_s>=required) shorten(effective_remaining_s-required);
  return until;
}

inline bool skipThrottledMinisatPoll(bool local_pending,bool first_sample,
                                    bool forced_offline,bool globally_claimed,
                                    uint64_t current_generation,
                                    uint64_t local_generation,uint64_t now_ns,
                                    uint64_t cheap_poll_ns,uint64_t until_ns) {
  // Claimed paths retain their original callback and once-per-PID stop event.
  // Pending helpers and forced fixtures always retain the original poll path.
  return !local_pending && !first_sample && !forced_offline && !globally_claimed
      && current_generation==local_generation && cheap_poll_ns
      && now_ns>=cheap_poll_ns && now_ns<until_ns;
}
}  // namespace steersmt
#endif
