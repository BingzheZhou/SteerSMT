// Read-only MiniSat observer prototype. No HTTP, solver interruption, clause
// insertion, model inspection, branch fork or shared request claim.
#ifndef CVC5_PROP_MINISAT_STEER_SHADOW_H
#define CVC5_PROP_MINISAT_STEER_SHADOW_H

#include "prop/cadical/stall_gate.h"
#include <cstdint>
#include <string>

namespace cvc5::internal::Minisat {
struct SteerShadowState
{
  explicit SteerShadowState(const ::steersmt::StallConfig& config,
                            uint64_t process,
                            uint64_t origin)
      : owner(process), epoch(origin), gate(config)
  {
  }
  uint64_t owner;
  uint64_t epoch;
  uint64_t lastSample = 0;
  uint64_t sequence = 0;
  std::string inputLogic = "missing";
  ::steersmt::StallGate gate;
};
}  // namespace cvc5::internal::Minisat
#endif
