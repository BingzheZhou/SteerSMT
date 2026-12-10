// Optional QF_BV fallback. Reads native observations only; never mutates a solver.
#pragma once
#include "stall_gate.h"
#include <tuple>
#include <vector>
namespace steersmt::bvhighconflict {
struct Identity {
  int64_t pid=0;uintptr_t context=0;uint64_t native_epoch=0,generation=0;
  int64_t strategy=-1;std::string stage_kind;
  bool operator==(const Identity& other) const {
    return std::tie(pid,context,native_epoch,generation,strategy,stage_kind)==
      std::tie(other.pid,other.context,other.native_epoch,other.generation,other.strategy,other.stage_kind);
  }
};
struct Observation {
  Identity identity;
  steersmt::SearchSample s;
  bool original_bv=true, native_bv=true, admitted=true, native_available=true;
  bool safe=true, claimed=false, budget_known=true;
  uint64_t atoms=1;
  double elapsed=0, remaining=600;
};
struct Decision {
  bool eligible=false;
  bool history_available=false;
  std::string reason;
  std::vector<steersmt::SearchSample> edges;
  std::vector<double> rates, cpu_s;
  uint64_t epoch_conflicts=0, max_atoms=0;
};
class HighConflictGate {
 public:
  explicit HighConflictGate(double warmup=120, bool enabled=false)
      : warmup_(warmup),enabled_(enabled) {}
  void reset(){rows_.clear();prev_.reset();identity_.reset();base_c_=0;max_atoms_=0;}
  Decision observe(const Observation& o) {
    Decision out;
    auto reject=[&](const char* reason,bool clear=false){
      if(clear)reset();
      out.reason=reason;return out;
    };
    if(!enabled_)return reject("disabled",true);
    if(!o.original_bv||!o.native_bv)return reject("not_original_and_native_qfbv",true);
    if(o.claimed)return reject("already_attempted");
    if(!o.budget_known||!std::isfinite(o.remaining)||o.remaining<90
        ||!std::isfinite(o.elapsed)||o.elapsed<0)
      return reject("budget_unavailable_or_below_90",true);
    if(o.identity.pid<=0||!o.identity.context||!o.identity.native_epoch
        ||!o.identity.generation||(o.identity.stage_kind!="finite"&&o.identity.stage_kind!="unbounded"))
      return reject("missing_identity",true);
    if(identity_ && !(*identity_==o.identity))reset();
    // Identity changes invalidate even on an unadmitted phase. Such a
    // callback cannot supply a CPU/count sample or become a trigger point.
    if(!o.admitted)return reject("non_admitted_phase");
    const auto& s=o.s;
    if(!o.native_available||!s.conflicts||!s.decisions||!s.restarts
        ||!s.propagations||!s.process_cpu_ns)
      return reject("missing_native_or_clock",true);
    if(!o.atoms)return reject("no_usable_atoms",true);
    if(prev_){
      const auto& p=*prev_;
      if(s.epoch!=p.epoch)reset();
      else if(s.monotonic_ns<=p.monotonic_ns||*s.process_cpu_ns<*p.process_cpu_ns
          ||*s.conflicts<*p.conflicts||*s.decisions<*p.decisions
          ||*s.restarts<*p.restarts||*s.propagations<*p.propagations)
        return reject("clock_or_counter_regression",true);
      else if(double(s.monotonic_ns-p.monotonic_ns)/1e9>2)reset();
    }
    if(!prev_)base_c_=*s.conflicts;
    identity_=o.identity;
    prev_=s;max_atoms_=std::max(max_atoms_,o.atoms);rows_.push_back(s);
    out.history_available=true;out.epoch_conflicts=*s.conflicts-base_c_;out.max_atoms=max_atoms_;
    // Bound memory without throwing away any needed 3x10 CPU-second edge.
    // At most 2 wall seconds per admitted gap; a single-threaded process
    // consumes no more CPU than wall time. Keep 36 CPU seconds plus an edge.
    while(rows_.size()>2 && *s.process_cpu_ns-*rows_[1].process_cpu_ns>36000000000ULL)
      rows_.pop_front();
    if(!o.safe)return reject("unsafe_current_point");
    if(o.elapsed<warmup_)return reject("elapsed_guard");
    std::array<size_t,4> edges{};edges[3]=rows_.size()-1;
    for(int w=2;w>=0;--w){
      size_t end=edges[w+1],i=end;
      while(i>0&&*rows_[end].process_cpu_ns-*rows_[i].process_cpu_ns<10000000000ULL)--i;
      if(*rows_[end].process_cpu_ns-*rows_[i].process_cpu_ns<10000000000ULL)
        return reject("three_cpu_windows_missing");
      edges[w]=i;
    }
    for(auto i:edges)out.edges.push_back(rows_[i]);
    for(size_t w=0;w<3;++w){
      const auto&a=rows_[edges[w]];const auto&b=rows_[edges[w+1]];
      const double cpu=double(*b.process_cpu_ns-*a.process_cpu_ns)/1e9;
      out.cpu_s.push_back(cpu);out.rates.push_back(double(*b.conflicts-*a.conflicts)/cpu);
    }
    for(auto rate:out.rates)if(rate<1000)return reject("a_window_below_1000_conflicts_per_cpu_s");
    // Division avoids multiplying an unbounded observed atom count.
    if(out.epoch_conflicts/1000<max_atoms_)
      return reject("epoch_conflicts_below_1000_per_max_mapped_atom");
    out.eligible=true;out.reason="sustained_high_conflict_activity";return out;
  }
 private:
  double warmup_;bool enabled_;
  std::deque<steersmt::SearchSample> rows_;
  std::optional<steersmt::SearchSample> prev_;
  std::optional<Identity> identity_;
  uint64_t base_c_=0,max_atoms_=0;
};
}
