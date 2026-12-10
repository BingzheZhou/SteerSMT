#ifndef STEERSMT_LLM_IPC_H
#define STEERSMT_LLM_IPC_H
#include "llm_client.h"
#include "vendor/json.hpp"
#include <cmath>
namespace steersmt {
inline std::string encodeResponse(const z3llm::LLMResponse& r,double latency) {
  nlohmann::json j={{"schema","steersmt_llm_result_v1"},{"valid",r.valid},
    {"api_error",r.apiError},{"usage_known",r.usageKnown},
    {"response_model",r.responseModel},{"prompt_tokens",r.promptTokens},
    {"completion_tokens",r.completionTokens},{"latency_s",latency},
    {"lemmas",nlohmann::json::array()}};
  for(const auto& l:r.lemmas)j["lemmas"].push_back(l.clause);
  return j.dump();
}
inline bool decodeResponse(const std::string& payload,z3llm::LLMResponse& result,
                           double& latency) {
  const auto j=nlohmann::json::parse(payload,nullptr,false);
  try {
    if(j.is_discarded()||!j.is_object()||j.at("schema")!="steersmt_llm_result_v1"
       ||!j.at("valid").is_boolean()||!j.at("api_error").is_boolean()
       ||!j.at("usage_known").is_boolean()||!j.at("response_model").is_string()
       ||!j.at("prompt_tokens").is_number_unsigned()
       ||!j.at("completion_tokens").is_number_unsigned()
       ||!j.at("latency_s").is_number()||!j.at("lemmas").is_array())return false;
    const double seconds=j.at("latency_s").get<double>();
    if(!std::isfinite(seconds)||seconds<0||seconds>35)return false;
    z3llm::LLMResponse r;
    r.valid=j.at("valid").get<bool>();r.apiError=j.at("api_error").get<bool>();
    r.usageKnown=j.at("usage_known").get<bool>();
    r.responseModel=j.at("response_model").get<std::string>();
    if(r.responseModel.size()>256||j.at("lemmas").size()>64)return false;
    r.promptTokens=j.at("prompt_tokens").get<size_t>();
    r.completionTokens=j.at("completion_tokens").get<size_t>();
    for(const auto& x:j.at("lemmas")) {
      if(!x.is_string()||x.get_ref<const std::string&>().size()>16000)return false;
      r.lemmas.push_back({x.get<std::string>(),{}});
    }
    result=std::move(r);latency=seconds;return true;
  }catch(...){return false;}
}
}
#endif
