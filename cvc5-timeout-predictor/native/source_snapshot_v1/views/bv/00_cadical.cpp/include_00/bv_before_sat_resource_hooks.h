#ifndef STEERSMT_BV_BEFORE_SAT_RESOURCE_HOOKS_H
#define STEERSMT_BV_BEFORE_SAT_RESOURCE_HOOKS_H

#include "prop/cadical/bv_before_sat_observation.h"
#include "util/resource_manager.h"

namespace cvc5::internal::prop::paper_gate::before_sat {

inline void mark(Stage stage) noexcept
{
  local().milestone(stage);
}

inline void resourceSpent(Resource resource) noexcept
{
  switch (resource)
  {
    case Resource::PreprocessStep: local().charged(Charge::PREPROCESS); break;
    case Resource::RewriteStep: local().charged(Charge::REWRITE); break;
    case Resource::CnfStep: local().charged(Charge::CNF); break;
    default: break;
  }
}

}  // namespace cvc5::internal::prop::paper_gate::before_sat
#endif
