#ifndef STEERSMT_LLM_CONNECT_OVERRIDE_H
#define STEERSMT_LLM_CONNECT_OVERRIDE_H
#include <string>
namespace steersmt {
struct ConnectOverride {
  bool configured=false;
  bool valid=true;
  std::string entry;
};
inline ConnectOverride deepseekLoopbackOverride(const char* raw,
                                               const std::string& endpoint) {
  ConnectOverride out;if(!raw)return out;out.configured=true;
  if(endpoint!="https://api.deepseek.com/chat/completions"||!*raw){out.valid=false;return out;}
  unsigned port=0;
  for(const char* p=raw;*p;++p){
    if(*p<'0'||*p>'9'||port>65535/10){out.valid=false;return out;}
    port=port*10+unsigned(*p-'0');
    if(port>65535){out.valid=false;return out;}
  }
  if(!port){out.valid=false;return out;}
  out.entry="api.deepseek.com:443:127.0.0.1:"+std::to_string(port);return out;
}
}
#endif
