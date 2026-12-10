// Experimental timer control, not a timeout predictor or native heuristic.
#ifndef STEERSMT_TIME_ONLY_CONTROL_V29_H
#define STEERSMT_TIME_ONLY_CONTROL_V29_H
#include "prop/cadical/query_call_floor.h"
#include <cstring>

namespace steersmt::timecontrol {
struct Settings {
  bool valid=true;
  bool enabled=false;
  queryfloor::Settings at;
};
inline bool supportedInput(const char* value) noexcept {
  return value&&(!std::strcmp(value,"QF_LIA")||!std::strcmp(value,"QF_LRA")
      ||!std::strcmp(value,"QF_NIA")||!std::strcmp(value,"QF_BV"));
}
template<class Getenv> inline Settings parse(Getenv get) noexcept {
  Settings out;const char* flag=get("CVC5_STEER_TIME_ONLY_CONTROL");
  // Disabled does not inspect the cutoff or other new validation inputs.
  if(!flag||!std::strcmp(flag,"0"))return out;
  if(std::strcmp(flag,"1")){out.valid=false;return out;}
  out.enabled=true;
  const char* raw=get("CVC5_STEER_TIME_ONLY_AT_S");
  const char* mode=get("CVC5_STEER_MODE");
  out.at=queryfloor::parse(raw);
  out.valid=raw&&out.at.valid&&mode
      &&(!std::strcmp(mode,"async")||!std::strcmp(mode,"shadow"))
      &&supportedInput(get("CVC5_STEER_INPUT_LOGIC"));
  const char* probe=get("CVC5_STEER_TIMEOUT_PREDICTION_PROBE");
  const char* force=get("CVC5_STEER_STUB_FORCE_GATE");
  if((probe&&!std::strcmp(probe,"1"))||(force&&!std::strcmp(force,"1")))out.valid=false;
  return out;
}
inline const Settings& settings() {
  static const Settings value=parse([](const char* key){return std::getenv(key);});
  return value;
}
inline bool elapsedAllows(const Settings& s,uint64_t start,uint64_t now) noexcept {
  return s.valid&&s.enabled&&start>0&&now>=start&&!s.at.beyond_nanosecond_range
      &&now-start>=s.at.nanoseconds;
}
struct PoolThrottle {
  uint64_t pid=0,context=0,epoch=0,generation=0,last=0;bool recorded=false;
  bool allows(uint64_t p,uint64_t c,uint64_t e,uint64_t g,uint64_t now) noexcept {
    if(!p||!c||!e||!g||!now)return false;
    if(pid!=p||context!=c||epoch!=e||generation!=g){pid=p;context=c;epoch=e;generation=g;last=now;recorded=true;return true;}
    if(!recorded){last=now;recorded=true;return true;}
    if(now<last){last=now;return false;}
    if(now-last<250000000ULL)return false;
    last=now;return true;
  }
};
inline bool budgetAllows(double globalRemaining,double effectiveRemaining) noexcept {
  // Preserve the original 30s request + 60s branch reserve on both clocks.
  return std::isfinite(globalRemaining)&&std::isfinite(effectiveRemaining)
      &&globalRemaining>=90.0&&effectiveRemaining>=90.0;
}
}  // namespace steersmt::timecontrol
#endif
