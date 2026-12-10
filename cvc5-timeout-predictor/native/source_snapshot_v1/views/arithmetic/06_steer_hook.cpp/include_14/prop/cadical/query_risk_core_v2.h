// Numeric core v2: explicit native-context invalidation and decoder time-reset parity.
// No native integration, IPC, calibrated model, CAS or API deployment.
#ifndef STEERSMT_QUERY_PREDICTOR_CORE_V2_H
#define STEERSMT_QUERY_PREDICTOR_CORE_V2_H
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace steersmt::queryrisk {
using Number=std::optional<double>;
constexpr size_t MaxWorkers=32,HistoryCapacity=128;
constexpr uint32_t FeatureSchema=0x51525001; // native-probe core, NOT legacy mapped-trail features
constexpr uint64_t Second=1000000000ULL;
enum class Frontend:uint8_t {Unknown,Mini,Cadical,EagerBv};
struct Identity {
 uint64_t query_start_ns=0,pid=0,context=0,epoch=0,generation=0;
 Frontend frontend=Frontend::Unknown;
 uint32_t native_logic=0,stage_kind=0;std::optional<int64_t> strategy_id;
 bool operator==(const Identity& b)const noexcept {
  return query_start_ns==b.query_start_ns&&pid==b.pid&&context==b.context&&epoch==b.epoch
   &&generation==b.generation&&frontend==b.frontend&&native_logic==b.native_logic
   &&stage_kind==b.stage_kind&&strategy_id==b.strategy_id;
 }
};
// Names match query_timeout_probe_v1; no legacy observed_trail_size alias exists.
struct Sample {
 Identity identity;uint64_t monotonic_ns=0;
 bool native_available=false,terminal=false,safe_point=false;
 std::optional<bool> native_in_search;
 std::optional<uint64_t> conflicts,decisions,propagations,process_cpu_ns;
 std::optional<uint64_t> native_trail_size,native_vars;
};
enum Metric:size_t {Conflicts,Decisions,Propagations,ProcessCpuS,NativeTrailSize,NativeVars,
 Cpu5ConflictRate,Cpu5DecisionRate,Cpu20ConflictRate,Cpu20DecisionRate,SampleAgeS,MetricCount};
struct Window {
 bool available=false;uint64_t from_ns=0,to_ns=0,actual_cpu_ns=0,actual_wall_ns=0;
 Number conflict_rate,decision_rate;
};
inline Number exactNumber(uint64_t x)noexcept {
 if(x>9007199254740992ULL)return std::nullopt;
 return static_cast<double>(x);
}
struct Point {uint64_t t=0,cpu=0,conflicts=0,decisions=0;};
enum class State:uint8_t {Unknown,Active,Retired};
struct Worker {
 bool registered=false,seen=false;uint64_t pid=0,registration_token=0;
 State state=State::Unknown;Sample latest;
 std::array<Point,HistoryCapacity> history{};size_t count=0,next=0;
 bool history_evicted=false;
 void clearHistory()noexcept{count=next=0;history_evicted=false;}
 const Point& back(size_t n)const noexcept{return history[(next+HistoryCapacity-n)%HistoryCapacity];}
 Window window(uint64_t cpu_span)const noexcept {
  Window out;if(!cpu_span||count<2)return out;const auto& end=back(1);
  for(size_t n=2;n<=count;++n){const auto& start=back(n);
   if(end.cpu<start.cpu||end.t<=start.t)return out;
   if(end.cpu-start.cpu<cpu_span)continue;
   out.available=true;out.from_ns=start.t;out.to_ns=end.t;out.actual_cpu_ns=end.cpu-start.cpu;out.actual_wall_ns=end.t-start.t;
   const auto dc=exactNumber(end.conflicts-start.conflicts),dd=exactNumber(end.decisions-start.decisions);
   const double seconds=static_cast<double>(out.actual_cpu_ns)/double(Second);
   if(dc)out.conflict_rate=*dc/seconds;
   if(dd)out.decision_rate=*dd/seconds;
   return out;
  }return out;
 }
};
struct AggregateMetric {Number min,max,q50;size_t known=0,missing=0;};
struct Aggregate {
 std::array<AggregateMetric,MetricCount> metrics{};
 size_t registered=0,fresh_active=0,stale_active=0,registered_unknown=0,explicit_retired=0;
 bool population_complete=false,capacity_exceeded=false;
};
class Registry {
 std::array<Worker,MaxWorkers> workers_{};uint64_t query_start_=0;bool overflow_=false;
 Worker* find(uint64_t pid)noexcept{for(auto& w:workers_)if(w.registered&&w.pid==pid)return &w;return nullptr;}
 public:
 explicit Registry(uint64_t query_start)noexcept:query_start_(query_start){}
 bool expect(uint64_t pid,uint64_t registration_token)noexcept {
  if(!pid||!registration_token)return false;
  auto* found=find(pid);
  if(found){if(found->registration_token!=registration_token){*found=Worker{};found->registered=true;found->pid=pid;found->registration_token=registration_token;}return true;}
  for(auto& w:workers_)if(!w.registered){w.registered=true;w.pid=pid;w.registration_token=registration_token;return true;}
  overflow_=true;return false;
 }
 bool retire(uint64_t pid,uint64_t token)noexcept {
  auto* w=find(pid);if(!w||w->registration_token!=token)return false;
  w->state=State::Retired;w->clearHistory();return true;
 }
 // An actual frontend invalidate ends observed context history, not PID life.
 bool invalidate(uint64_t pid,uint64_t token)noexcept {
  auto* w=find(pid);if(!w||w->registration_token!=token||w->state==State::Retired)return false;
  w->state=State::Unknown;w->clearHistory();return true;
 }
 bool observe(uint64_t token,const Sample& s)noexcept {
  auto* w=find(s.identity.pid);if(!w||w->registration_token!=token||w->state==State::Retired)return false;
  if(s.identity.query_start_ns!=query_start_||!query_start_||s.monotonic_ns<query_start_
   ||(s.identity.frontend!=Frontend::Mini&&s.identity.frontend!=Frontend::Cadical&&s.identity.frontend!=Frontend::EagerBv)||!s.identity.context
   ||(s.identity.strategy_id&&*s.identity.strategy_id<0)
   ||(s.identity.frontend!=Frontend::Mini&&s.native_vars)){
   w->state=State::Unknown;w->clearHistory();return false;
  }
  const bool changed=!w->seen||!(w->latest.identity==s.identity);
  if(w->seen&&s.monotonic_ns<=w->latest.monotonic_ns){w->latest=s;w->state=State::Unknown;w->clearHistory();return false;}
  if(changed)w->clearHistory();
  w->seen=true;w->latest=s;
  // terminal marks a native context endpoint, NOT proof that a PID exited.
  if(s.terminal||!s.native_available||!s.native_in_search||!*s.native_in_search){w->state=State::Unknown;w->clearHistory();return true;}
  w->state=State::Active;
  if(!s.process_cpu_ns||!s.conflicts||!s.decisions||!s.identity.native_logic||!s.identity.stage_kind||!s.identity.strategy_id){w->clearHistory();return true;}
  Point p{s.monotonic_ns,*s.process_cpu_ns,*s.conflicts,*s.decisions};
  if(w->count){const auto& last=w->back(1);if(p.cpu<last.cpu||p.conflicts<last.conflicts||p.decisions<last.decisions)w->clearHistory();}
  if(w->count==HistoryCapacity)w->history_evicted=true;else ++w->count;
  w->history[w->next]=p;w->next=(w->next+1)%HistoryCapacity;return true;
 }
 const Worker* worker(uint64_t pid)const noexcept {for(const auto& w:workers_)if(w.registered&&w.pid==pid)return &w;return nullptr;}
 Aggregate aggregate(uint64_t now,uint64_t freshness_ns,bool population_complete)const noexcept {
  Aggregate out;out.population_complete=population_complete;out.capacity_exceeded=overflow_;
  std::array<std::array<double,MaxWorkers>,MetricCount> values{};
  for(const auto& w:workers_){if(!w.registered)continue;++out.registered;
   if(w.state==State::Retired){++out.explicit_retired;continue;}
   if(w.state==State::Unknown||!w.seen){++out.registered_unknown;continue;}
   if(now<w.latest.monotonic_ns){++out.registered_unknown;continue;}
   if(now-w.latest.monotonic_ns>freshness_ns){++out.stale_active;continue;}
   ++out.fresh_active;const auto& s=w.latest;std::array<Number,MetricCount> row{};
   if(s.conflicts)row[Conflicts]=exactNumber(*s.conflicts);
   if(s.decisions)row[Decisions]=exactNumber(*s.decisions);
   if(s.propagations)row[Propagations]=exactNumber(*s.propagations);
   if(s.process_cpu_ns)row[ProcessCpuS]=double(*s.process_cpu_ns)/double(Second);
   if(s.native_trail_size)row[NativeTrailSize]=exactNumber(*s.native_trail_size);
   if(s.native_vars)row[NativeVars]=exactNumber(*s.native_vars);
   row[SampleAgeS]=double(now-s.monotonic_ns)/double(Second);
   const auto a=w.window(5*Second),b=w.window(20*Second);
   row[Cpu5ConflictRate]=a.conflict_rate;row[Cpu5DecisionRate]=a.decision_rate;
   row[Cpu20ConflictRate]=b.conflict_rate;row[Cpu20DecisionRate]=b.decision_rate;
   for(size_t i=0;i<MetricCount;++i)if(row[i])values[i][out.metrics[i].known++]=*row[i];
  }
  for(size_t i=0;i<MetricCount;++i){auto& m=out.metrics[i];m.missing=out.fresh_active-m.known;
   if(m.known){std::sort(values[i].begin(),values[i].begin()+m.known);m.min=values[i][0];m.max=values[i][m.known-1];m.q50=values[i][(m.known-1)/2];}}
  return out;
 }
};
// The last five values are observed-population evidence, not invented total workers.
constexpr size_t FeatureCount=13;
using Features=std::array<Number,FeatureCount>;
inline Features features(const Aggregate& a)noexcept {
 Features x{};const Metric mapping[8]={Conflicts,Decisions,ProcessCpuS,NativeTrailSize,Cpu5ConflictRate,Cpu5DecisionRate,Cpu20ConflictRate,Cpu20DecisionRate};
 for(size_t i=0;i<8;++i)x[i]=a.metrics[mapping[i]].q50;
 x[8]=double(a.fresh_active);x[9]=double(a.stale_active);x[10]=double(a.registered_unknown);
 x[11]=double(a.explicit_retired);x[12]=a.population_complete?0.0:1.0;return x;
}
enum class Calibration:uint8_t {Unvalidated,ValidatedExternalArtifact};
enum class Contract:uint8_t {PartialWithPopulationMasks,CompletePopulation};
struct Parameters {
 uint32_t feature_schema=FeatureSchema;Calibration calibration=Calibration::Unvalidated;
 Contract contract=Contract::PartialWithPopulationMasks;
 std::array<double,FeatureCount> log_mean{},log_std{},value_weight{},mask_mean{},mask_std{},mask_weight{};
 std::array<bool,FeatureCount> value_active{},mask_active{};
 double intercept=0,threshold=0.5;size_t minimum_fresh_workers=1;
};
inline bool valid(const Parameters& p)noexcept {
 if(p.feature_schema!=FeatureSchema||!std::isfinite(p.intercept)||!std::isfinite(p.threshold)||p.threshold<0||p.threshold>1||!p.minimum_fresh_workers||p.minimum_fresh_workers>MaxWorkers)return false;
 if(p.contract!=Contract::PartialWithPopulationMasks&&p.contract!=Contract::CompletePopulation)return false;
 for(size_t i=0;i<FeatureCount;++i){if(!std::isfinite(p.value_weight[i])||!std::isfinite(p.mask_weight[i])||!std::isfinite(p.log_mean[i])||!std::isfinite(p.log_std[i])||!std::isfinite(p.mask_mean[i])||!std::isfinite(p.mask_std[i]))return false;
  if(p.value_active[i]&&(!std::isfinite(p.log_mean[i])||!std::isfinite(p.log_std[i])||p.log_std[i]<=0))return false;
  if(p.mask_active[i]&&(!std::isfinite(p.mask_mean[i])||!std::isfinite(p.mask_std[i])||p.mask_std[i]<=0))return false;
 }return true;
}
struct Admission {bool safe_point=false,current_identity=false,floor_allows=false,scope_allows=false,already_claimed=false;Number global_remaining_s,effective_remaining_s;};
enum class Reason:uint8_t {InvalidModel,Uncalibrated,NoFreshData,PopulationContract,InvalidFeature,UnsafeOrBudget,BelowThreshold,ThresholdReached};
struct Decision {bool armed=false;Number score;Reason reason=Reason::InvalidModel;};
inline Decision evaluate(const Aggregate& a,const Parameters& p,const Admission& gate)noexcept {
 Decision d;if(!valid(p))return d;
 if(p.calibration!=Calibration::ValidatedExternalArtifact){d.reason=Reason::Uncalibrated;return d;}
 if(a.fresh_active<p.minimum_fresh_workers||a.capacity_exceeded){d.reason=Reason::NoFreshData;return d;}
 if(p.contract==Contract::CompletePopulation&&(!a.population_complete||a.stale_active||a.registered_unknown)){d.reason=Reason::PopulationContract;return d;}
 const auto x=features(a);long double z=p.intercept;
 for(size_t i=0;i<FeatureCount;++i){if(x[i]&&(!std::isfinite(*x[i])||*x[i]<0)){d.reason=Reason::InvalidFeature;return d;}
  if(p.value_active[i]&&x[i])z+=(static_cast<long double>(std::log1p(*x[i]))-p.log_mean[i])/p.log_std[i]*p.value_weight[i];
  if(p.mask_active[i])z+=(static_cast<long double>(x[i]?0.0:1.0)-p.mask_mean[i])/p.mask_std[i]*p.mask_weight[i];
 }
 if(!std::isfinite(z)){d.reason=Reason::InvalidModel;return d;}
 const double score=z>=0?1.0/(1.0+std::exp(-static_cast<double>(z))):std::exp(static_cast<double>(z))/(1.0+std::exp(static_cast<double>(z)));
 d.score=score;
 if(!gate.safe_point||!gate.current_identity||!gate.floor_allows||!gate.scope_allows||gate.already_claimed
  ||!gate.global_remaining_s||!gate.effective_remaining_s||!std::isfinite(*gate.global_remaining_s)||!std::isfinite(*gate.effective_remaining_s)||*gate.global_remaining_s<90||*gate.effective_remaining_s<90){d.reason=Reason::UnsafeOrBudget;return d;}
 d.armed=score>=p.threshold;d.reason=d.armed?Reason::ThresholdReached:Reason::BelowThreshold;return d;
}
} // namespace steersmt::queryrisk
#endif
