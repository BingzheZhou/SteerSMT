#pragma once
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <sstream>
#include <string>
#include <string_view>

namespace steersmt::niascope {
struct Settings {
  bool valid=true,enabled=false,environment_override=false;
  std::string error_key,input_logic="missing";
};
inline Settings loadSettings(const std::function<const char*(const char*)>& get) {
  Settings out;
  if(const char* raw=get("CVC5_STEER_NIA_SMT_ONLY")) {
    out.environment_override=true;
    if(!std::strcmp(raw,"0"))out.enabled=false;
    else if(!std::strcmp(raw,"1"))out.enabled=true;
    else{out.valid=false;out.error_key="CVC5_STEER_NIA_SMT_ONLY";}
  }
  if(const char* raw=get("CVC5_STEER_INPUT_LOGIC")) {
    out.input_logic="invalid";
    for(const char* value:{"QF_LIA","QF_LRA","QF_NIA","QF_BV"})
      if(!std::strcmp(raw,value)){out.input_logic=value;break;}
  }
  if(out.valid&&out.enabled&&(out.input_logic=="missing"||out.input_logic=="invalid")) {
    out.valid=false;out.error_key="CVC5_STEER_INPUT_LOGIC";
  }
  return out;
}
// Initialized only after the existing ordinary-OFF early return. No new public
// ABI or shared CAS is added; this immutable object is shared by the two TUs.
inline const Settings& settings() {
  static const Settings value=loadSettings([](const char* key){return std::getenv(key);});
  return value;
}
inline const char* canonicalFrontend(std::string_view frontend) {
  if(frontend=="minisat_cdclt")return "minisat_cdclt";
  if(frontend=="cadical_cdclt")return "cadical_cdclt";
  if(frontend=="eager_bv")return "eager_bv";
  return "unknown";
}
struct Decision {bool allowed;const char* reason;};
inline Decision evaluate(const Settings& s,std::string_view frontend,bool identityKnown) {
  if(!s.valid)return {false,"invalid_configuration"};
  if(!s.enabled)return {true,"scope_flag_disabled"};
  if(s.input_logic!="QF_NIA")return {true,"original_logic_not_NIA"};
  if(!identityKnown)return {false,"original_NIA_frontend_identity_unknown"};
  if(frontend=="minisat_cdclt"||frontend=="cadical_cdclt")
    return {true,"original_NIA_native_SMT_frontend"};
  return {false,frontend=="eager_bv"?"original_NIA_eager_BV_request_denied":"original_NIA_unknown_frontend_denied"};
}
struct Identity {
  uint64_t pid=0;
  uintptr_t context=0;
  uint64_t epoch=0,generation=0;
  const char* frontend="unknown";
};
// At most one decision event for a process/context/generation identity. Neither
// this observer nor evaluate() owns or mutates the request CAS/helper/history.
struct DecisionLog {
  bool present=false;
  Identity previous;
  bool shouldEmit(const Identity& id) {
    if(present&&previous.pid==id.pid&&previous.context==id.context
       &&previous.epoch==id.epoch&&previous.generation==id.generation
       &&!std::strcmp(previous.frontend,id.frontend))return false;
    previous=id;present=true;return true;
  }
};
inline DecisionLog& decisionLog(){static DecisionLog log;return log;}
template<class Emit>
inline bool allowRequest(const Identity& id,Emit&& emit) {
  const auto& s=settings();
  if(!s.enabled&&s.valid)return true; // Default policy leaves existing paths cheap.
  const auto decision=evaluate(s,id.frontend,id.pid!=0&&id.context!=0);
  if(decisionLog().shouldEmit(id)) {
    std::ostringstream line;
    line<<"[steersmt-request-scope] {\"schema_version\":\"nia_smt_request_scope_event_v1\","
          "\"source_release\":\"v14_nia_smt_scope_20261110\",\"event\":\"request_scope_decision\","
        <<"\"pid\":"<<id.pid<<",\"context\":"<<id.context<<",\"epoch\":"<<id.epoch
        <<",\"identity_generation\":"<<id.generation<<",\"frontend\":\""<<id.frontend
        <<"\",\"input_logic\":\""<<s.input_logic<<"\",\"flag\":"<<(s.enabled?1:0)
        <<",\"request_allowed\":"<<(decision.allowed?"true":"false")
        <<",\"reason\":\""<<decision.reason
        <<"\",\"api_attempt\":false,\"cas_modified_by_scope_check\":false}";
    emit(line.str());
  }
  return decision.allowed;
}
inline std::string settingsJson(const Settings& s,bool otherConfigValid) {
  std::ostringstream line;
  line<<"{\"schema_version\":\"nia_smt_request_scope_config_v1\","
        "\"source_release\":\"v14_nia_smt_scope_20261110\",\"valid\":"<<(s.valid?"true":"false")
      <<",\"flag\":"<<(s.enabled?1:0)<<",\"input_logic\":\""<<s.input_logic
      <<"\",\"error_key\":\""<<s.error_key<<"\",\"configuration_status\":\""
      <<(s.environment_override?"EXPLICIT_ENVIRONMENT":"DEFAULT")
      <<"\",\"effective_restriction\":"<<(s.valid&&s.enabled&&s.input_logic=="QF_NIA"&&otherConfigValid?"true":"false")
      <<",\"allowed_original_NIA_frontends\":[\"minisat_cdclt\",\"cadical_cdclt\"],"
        "\"other_original_logics_unchanged\":true,\"pending_response_path_unchanged\":true,"
        "\"denial_consumes_CAS\":false,\"denial_sets_finished\":false,\"native_strategies_unchanged\":true}";
  return line.str();
}
}
