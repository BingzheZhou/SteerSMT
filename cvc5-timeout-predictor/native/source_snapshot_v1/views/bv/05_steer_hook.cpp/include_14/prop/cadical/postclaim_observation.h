// Observation policy only: no native mutation, helper operation, or shared claim.
#ifndef STEERSMT_POSTCLAIM_OBSERVATION_V12_H
#define STEERSMT_POSTCLAIM_OBSERVATION_V12_H

namespace steersmt {
inline constexpr const char* postclaimObservationPolicy() {
  return "keep_pending_skip_finished_or_claimed_v1";
}
inline constexpr const char* postclaimObservationSource() {
  return "v12_observation_stop_20261110";
}
inline constexpr bool shouldCollectExpensiveObservation(bool async_mode,
                                                        bool local_pending,
                                                        bool local_finished,
                                                        bool global_claimed) {
  // The owner must retain its pending-helper observation/response path.
  if (local_pending) return true;
  if (local_finished) return false;
  // Pure shadow remains fully observable, even under a synthetic claimed state.
  return !async_mode || !global_claimed;
}
}  // namespace steersmt
#endif
