// UNMEASURED V20 opt-in configuration. No dynamic storage or conversion.
#ifndef STEERSMT_HOST_FEATURE_CONFIG_V20_H
#define STEERSMT_HOST_FEATURE_CONFIG_V20_H
#include <cstdlib>
#include <cstring>
namespace steersmt::hostfeatures {
struct Settings {
  bool valid=true,sparse_nia=false,focus_snapshot=false;
  const char* error_key="";
};
template<class Get> Settings load(Get get) noexcept {
  Settings out;
  const auto flag=[&](const char* key,bool& target) {
    if(const char* raw=get(key)) {
      if(!std::strcmp(raw,"0"))target=false;
      else if(!std::strcmp(raw,"1"))target=true;
      else{out.valid=false;out.error_key=key;}
    }
  };
  flag("CVC5_STEER_SPARSE_NIA",out.sparse_nia);
  flag("CVC5_STEER_FOCUS_SNAPSHOT",out.focus_snapshot);
  return out;
}
inline const Settings& settings() {
  static const Settings value=load([](const char* key){return std::getenv(key);});
  return value;
}
}
#endif
