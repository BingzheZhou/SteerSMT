// Read-only metadata for the original portfolio watchdog. Never changes timers.
#ifndef STEERSMT_NATIVE_STAGE_BUDGET_H
#define STEERSMT_NATIVE_STAGE_BUDGET_H
#include "steer_async_api.h"
#include <algorithm>
#include <cmath>
#include <limits>
namespace steersmt {
class NativeStageBudget {
 public:
  void unbounded(int64_t strategy=-1) {
    d_strategy=strategy;d_deadline=0;
    d_kind=strategy>=-1?"unbounded":"invalid";
  }
  void begin(uint64_t strategy,double timeoutMs,uint64_t now) {
    d_strategy=strategy;d_deadline=0;
    if(!std::isfinite(timeoutMs)||timeoutMs<0
       ||strategy>uint64_t(std::numeric_limits<int64_t>::max())){d_kind="invalid";return;}
    if(timeoutMs==0){d_kind="unbounded";return;}
    const long double delta=static_cast<long double>(timeoutMs)*1000000;
    if(delta>std::numeric_limits<uint64_t>::max()-now){d_kind="invalid";return;}
    d_deadline=now+static_cast<uint64_t>(delta);d_kind="finite";
  }
  cvc5::internal::prop::steer::StageBudgetSnapshot snapshot(
      uint64_t start,double budget,uint64_t now) const {
    cvc5::internal::prop::steer::StageBudgetSnapshot out;
    out.strategy_id=d_kind=="not_reported"?-1:d_strategy;
    out.stage_kind=d_kind;
    if(now<start||!std::isfinite(budget)||budget<=0)return out;
    out.global_remaining_s=std::max(0.,budget-double(now-start)/1e9);
    out.effective_remaining_s=out.global_remaining_s;
    if(d_kind=="finite"){
      out.stage_remaining_s=now>=d_deadline?0.:double(d_deadline-now)/1e9;
      out.effective_remaining_s=std::min(out.global_remaining_s,*out.stage_remaining_s);
    } else if(d_kind!="unbounded")out.effective_remaining_s=0;
    return out;
  }
 private:
  uint64_t d_deadline=0;
  int64_t d_strategy=-1;
  std::string d_kind="not_reported";
};
}
#endif
