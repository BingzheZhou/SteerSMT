// Post-response accepted-candidate budget only; no process-start initializer.
#ifndef CVC5__PROP__CADICAL__ACCEPTED_CANDIDATE_BUDGET_H
#define CVC5__PROP__CADICAL__ACCEPTED_CANDIDATE_BUDGET_H
#include "prop/cadical/bounded_stage_telemetry.h"
#include <cstdlib>
namespace cvc5::internal::prop::steer::candidatebudget {
struct Settings { unsigned limit=3; bool valid=true; bool explicit_value=false; };
constexpr Settings parse(const char* raw) noexcept {
  if(!raw)return {};
  if(raw[0]>='1'&&raw[0]<='3'&&raw[1]=='\0')
    return {unsigned(raw[0]-'0'),true,true};
  return {0,false,true};
}
// Call only after the one-shot response is decoded, at candidate admission.
inline Settings read() noexcept {
  return parse(std::getenv("CVC5_STEER_MAX_ACCEPTED_CANDIDATES"));
}
inline void report(Settings settings,size_t accepted,const char* backend) noexcept {
  if(!settings.explicit_value)return; // Unset retains the old event stream.
  boundedstage::ScopedEnvironment preserve;
  boundedstage::Writer<512> out;
  out.literal("[steersmt-candidate-budget] {\"schema_version\":\"accepted_candidate_budget_v1\",\"pid\":")
     .integer(getpid()).literal(",\"backend\":").quoted(backend)
     .literal(",\"configuration_valid\":").bytes(settings.valid?"true":"false",settings.valid?4:5)
     .literal(",\"accepted_cap\":");
  if(settings.valid)out.unsignedInteger(settings.limit);else out.literal("null");
  out.literal(",\"accepted_candidate_N\":").unsignedInteger(accepted)
     .literal(",\"scope\":\"post_response_admission_only\"}");
  (void)out.writeLine(STDERR_FILENO);
}
}
#endif
