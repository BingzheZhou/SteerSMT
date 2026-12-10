#ifndef STEERSMT_DYNAMIC_STALL_CONFIG_H
#define STEERSMT_DYNAMIC_STALL_CONFIG_H
#include "stall_gate.h"
#include <cerrno>
#include <cstdlib>
#include <functional>
#include <iomanip>
#include <sstream>
namespace steersmt {
struct GateSettings {
  StallConfig config;
  bool valid=true;
  bool environment_override=false;
  std::string error_key;
};
inline GateSettings loadGateSettings(const std::function<const char*(const char*)>& get) {
  GateSettings out;
  const auto number=[&](const char* key,double& target) {
    const char* raw=get(key);if(!raw)return;
    out.environment_override=true;
    bool lexical=*raw;
    for(const char* p=raw;*p;++p)
      if(!((*p>='0'&&*p<='9')||*p=='.'||*p=='e'||*p=='E'||*p=='+'||*p=='-'))lexical=false;
    errno=0;char* end=nullptr;const double value=std::strtod(raw,&end);
    if(!lexical||errno||end==raw||!end||*end||!std::isfinite(value)) {
      out.valid=false;out.error_key=key;return;
    }
    target=value;
  };
  number("CVC5_STEER_WINDOW_S",out.config.window_s);
  number("CVC5_STEER_CONFLICT_RATIO",out.config.conflict_rate_ratio);
  number("CVC5_STEER_WARMUP_S",out.config.warmup_s);
  if(out.valid && !validStallConfig(out.config)) {
    out.valid=false;out.error_key="invalid_gate_parameter_combination";
  }
  return out;
}
inline std::string gateSettingsJson(const GateSettings& s) {
  const auto& c=s.config;std::ostringstream o;o<<std::setprecision(17);
  o<<"{\"schema_version\":\"cvc5_dynamic_stall_config_v1\",\"valid\":"<<(s.valid?"true":"false")
   <<",\"configuration_status\":\""<<(s.environment_override?"EXPLICIT_ENVIRONMENT":"PRELIMINARY")<<'"'
   <<",\"error_key\":\""<<s.error_key<<'"'
   <<",\"window_s\":"<<c.window_s<<",\"sample_period_s\":"<<c.sample_period_s
   <<",\"max_sample_gap_s\":"<<c.max_sample_gap_s<<",\"warmup_s\":"<<c.warmup_s
   <<",\"min_reference_conflicts\":"<<c.min_reference_conflicts
   <<",\"conflict_rate_ratio\":"<<c.conflict_rate_ratio
   <<",\"decision_rate_ratio\":"<<c.decision_rate_ratio
   <<",\"repeated_trail_fraction\":"<<c.repeated_trail_fraction
   <<",\"min_trail_samples\":"<<c.min_trail_samples
   <<",\"request_timeout_s\":"<<c.request_timeout_s
   <<",\"min_branch_budget_s\":"<<c.min_branch_budget_s
   <<",\"require_cpu_time\":"<<(c.require_cpu_time?"true":"false")
   <<",\"max_api_attempts\":1,\"max_candidates\":3,\"max_clause_literals\":4}";
  return o.str();
}
}
#endif
