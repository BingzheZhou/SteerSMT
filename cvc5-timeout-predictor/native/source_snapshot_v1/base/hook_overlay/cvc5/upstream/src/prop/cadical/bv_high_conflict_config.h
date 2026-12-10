#pragma once
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iomanip>
#include <sstream>
#include <string>

namespace steersmt::bvhighconflict {
struct Settings {
  bool valid=true,enabled=false,environment_override=false;
  std::string error_key,input_logic="missing";
  bool original_bv() const{return input_logic=="QF_BV";}
};
inline Settings loadSettings(const std::function<const char*(const char*)>& get) {
  Settings out;
  const char* raw=get("CVC5_STEER_BV_HIGH_CONFLICT");
  if(raw){
    out.environment_override=true;
    if(!std::strcmp(raw,"0"))out.enabled=false;
    else if(!std::strcmp(raw,"1"))out.enabled=true;
    else{out.valid=false;out.error_key="CVC5_STEER_BV_HIGH_CONFLICT";}
  }
  if(const char* logic=get("CVC5_STEER_INPUT_LOGIC")){
    out.input_logic="invalid";
    for(const char* allowed:{"QF_LIA","QF_LRA","QF_NIA","QF_BV"})
      if(!std::strcmp(logic,allowed)){out.input_logic=logic;break;}
  }
  return out;
}
// Called only after initialize's existing ordinary-OFF early return, then
// reused by EagerBV. Inline function-local static is one ODR object in this DSO.
inline const Settings& settings() {
  static const Settings value=loadSettings([](const char* key){return std::getenv(key);});
  return value;
}
inline std::string settingsJson(const Settings& s,double sharedWarmup,bool otherConfigValid) {
  std::ostringstream out;out<<std::setprecision(17);
  out<<"{\"schema_version\":\"bv_high_conflict_config_v1\","
       "\"source_release\":\"v13_bv_high_conflict_20261110\","
       "\"valid\":"<<(s.valid?"true":"false")
     <<",\"flag\":"<<(s.enabled?1:0)
     <<",\"configuration_status\":\""<<(s.environment_override?"EXPLICIT_ENVIRONMENT":"DEFAULT")<<'"'
     <<",\"error_key\":\""<<s.error_key<<'"'
     <<",\"input_logic\":\""<<s.input_logic<<'"'
     <<",\"effective_enabled\":"<<(s.valid&&s.enabled&&s.original_bv()&&otherConfigValid?"true":"false")
     <<",\"requires_native_logic\":\"QF_BV\",\"warmup_s\":"<<sharedWarmup
     <<",\"warmup_source\":\"CVC5_STEER_WARMUP_S_shared_with_legacy\","
       "\"cpu_windows\":3,\"min_window_process_cpu_s\":10,"
       "\"min_conflicts_per_process_cpu_s\":1000,"
       "\"min_epoch_conflicts_per_max_usable_mapped_atom\":1000,"
       "\"max_adjacent_sample_wall_gap_s\":2,\"min_request_remaining_s\":90,"
       "\"scope\":\"original_and_native_QF_BV_only\","
       "\"combination\":\"legacy_OR_fallback\",\"shared_one_shot_claim\":true}";
  return out.str();
}
}
