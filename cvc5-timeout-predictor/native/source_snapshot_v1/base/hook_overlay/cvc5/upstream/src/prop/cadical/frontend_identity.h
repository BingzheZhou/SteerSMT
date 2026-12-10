#ifndef STEERSMT_FRONTEND_IDENTITY_H
#define STEERSMT_FRONTEND_IDENTITY_H
#include <cstdint>
#include <string>

namespace steersmt {
// The actual process-local identity core used by all native frontends. Only
// the request CAS and query clock are process-shared; this history is not.
struct ProcessFrontendHistory
{
  uint64_t pid=0;
  const void* context=nullptr;
  uint64_t epoch=0,generation=0,sequence=0;
  std::string name;
  bool matches(uint64_t process,const char* frontend,const void* owner,uint64_t solveEpoch) const
  {return pid==process&&context==owner&&epoch==solveEpoch&&name==frontend;}
  void invalidate(uint64_t process)
  {
    // Preserve the inherited generation when a fork changes PID. Resetting it
    // to zero could recreate a token already held by an inherited local gate.
    if(pid!=process){pid=process;sequence=0;}
    ++generation;++sequence;
    context=nullptr;epoch=0;name.clear();
  }
  void entered(const char* frontend,const void* owner,uint64_t solveEpoch)
  {context=owner;epoch=solveEpoch;name=frontend;++sequence;}
};
}
#endif
