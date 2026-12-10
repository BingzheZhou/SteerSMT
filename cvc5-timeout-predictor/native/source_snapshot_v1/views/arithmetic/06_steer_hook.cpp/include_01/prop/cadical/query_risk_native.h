#ifndef STEERSMT_QUERY_RISK_NATIVE_H
#define STEERSMT_QUERY_RISK_NATIVE_H
#include "prop/cadical/query_risk_model.h"
#include "prop/cadical/query_risk_numeric_wire.h"
#include "prop/cadical/timeout_probe.h"
#include "prop/cadical/phase_history.h"
#include "prop/cadical/phase_hybrid_timing.h"
#include "prop/cadical/phase_model.h"
#include "prop/cadical/phase_publisher.h"
#include "prop/cadical/ondemand_static_native.h"
#include "prop/cadical/native_attribution_clock.h"
#include <atomic>
#include <new>
#include <sys/mman.h>
#include <time.h>
namespace steersmt::nativerisk {
namespace bounded=::cvc5::internal::prop::steer::boundedstage;
template<size_t N> inline void writeLandmarks(bounded::Writer<N>& out) noexcept {
 out.literal("[");for(size_t i=0;i<Landmarks.size();++i){if(i)out.literal(",");out.unsignedInteger(Landmarks[i]);}out.literal("]");
}

struct PhaseHybridEnv {
 const char* logic;
 const char* scoreMin;
 const char* fallbackMin;
 const char* fallbackFloor;
 bool present() const noexcept {return logic || scoreMin || fallbackMin || fallbackFloor;}
};
inline PhaseHybridEnv phaseHybridEnv() noexcept {
 return {std::getenv("CVC5_STEER_PHASE_HYBRID_LOGIC"), std::getenv("CVC5_STEER_PHASE_HYBRID_SCORE_MIN_S"),
         std::getenv("CVC5_STEER_PHASE_HYBRID_FALLBACK_MIN_S"), std::getenv("CVC5_STEER_PHASE_HYBRID_FALLBACK_FLOOR_S")};
}
inline bool configured() noexcept {
 static const bool yes=[] {
  const char* p=std::getenv("CVC5_STEER_TIMEOUT_RISK");
  return (p&&*p&&std::strcmp(p,"0")) || phaseHybridEnv().present();
 }();
 return yes;
}
// Atomic words avoid a C++ data race even when a reader overlaps overwrite.
constexpr size_t WireWords=23;
struct Event {std::atomic<uint64_t> commit{0};std::array<std::atomic<uint64_t>,WireWords> words{};};
struct Slot {std::atomic<uint64_t> pid{0},token{0},written{0},writer{0};std::array<Event,queryrisk::HistoryCapacity> history{};};
struct SharedHistory {std::atomic<uint64_t> fault{0},landmarks{0},recommended_ns{0},forecast_slot{0};uint64_t query_start=0;std::array<Slot,queryrisk::MaxWorkers> slots{};std::atomic<uint64_t> attribution_due_pid{0};phasehybrid::Shared hybrid;};
static_assert(std::atomic<uint64_t>::is_always_lock_free,"shared native history needs lock-free atomic words");
static_assert(phasehybrid::Second == queryrisk::Second, "timed phase gate uses the query clock's units");
struct CaptureClaim {int bin=-1;uint64_t skipped_mask=0;bool capture=false;};
inline CaptureClaim claimLatestDue(std::atomic<uint64_t>& handled,uint64_t actualElapsedNs) noexcept {
 CaptureClaim out;out.bin=latestDueBin(actualElapsedNs);if(out.bin<0)return out;
 const uint64_t bit=uint64_t(1)<<out.bin,through=(bit<<1)-1;
 const uint64_t previous=handled.fetch_or(through,std::memory_order_seq_cst);
 out.capture=!(previous&bit);out.skipped_mask=through&~previous&~bit;return out;
}
inline bool latchFirstRecommendation(SharedHistory& shared,uint64_t now) noexcept {
 if(now<shared.query_start||shared.fault.load(std::memory_order_seq_cst))return false;
 uint64_t zero=0;return shared.recommended_ns.compare_exchange_strong(zero,now,std::memory_order_seq_cst);
}
// Isolated completion-cancel grace experiment. This never re-scores or moves
// the first-positive capture latch. Exact literals avoid allocation/FP parsing.
struct CallGrace {uint64_t nanoseconds=0;bool valid=true;};
inline CallGrace parseCallGrace(const char* raw) noexcept {
 if(!raw||!std::strcmp(raw,"0"))return {};
 if(!std::strcmp(raw,"15"))return {15*queryrisk::Second,true};
 if(!std::strcmp(raw,"20"))return {20*queryrisk::Second,true};
 return {0,false};
}
inline bool callGraceDue(uint64_t firstPositive,uint64_t now,uint64_t grace) noexcept {
 return firstPositive&&now>=firstPositive&&now-firstPositive>=grace;
}
inline bool admissionBudgetAllows(double globalRemaining,double effectiveRemaining) noexcept {
 return std::isfinite(globalRemaining)&&std::isfinite(effectiveRemaining)
     &&globalRemaining>=90&&effectiveRemaining>=90;
}

inline uint32_t logicTag(const char* p) noexcept {if(!p)return 0;const char* names[]={"QF_LIA","QF_LRA","QF_NIA","QF_BV","QF_LIRA","QF_UFLIA","QF_UFLRA","QF_UFNIA","QF_UFBV","QF_NRA","QF_UFNRA","QF_UFLIRA","ALL"};for(size_t i=0;i<sizeof(names)/sizeof(*names);++i)if(!std::strcmp(p,names[i]))return uint32_t(i+1);return 0;}
inline uint32_t stageTag(const char* p) noexcept {if(!p)return 0;if(!std::strcmp(p,"finite"))return 1;if(!std::strcmp(p,"unbounded"))return 2;return 0;}
inline queryrisk::Frontend front(const char* s) noexcept {if(!s)return queryrisk::Frontend::Unknown;if(!std::strcmp(s,"minisat_cdclt"))return queryrisk::Frontend::Mini;if(!std::strcmp(s,"cadical_cdclt"))return queryrisk::Frontend::Cadical;if(!std::strcmp(s,"eager_bv"))return queryrisk::Frontend::EagerBv;return queryrisk::Frontend::Unknown;}
struct Wire {std::array<uint64_t,WireWords> w{};};
// kind1 sample,2 native-context invalidate,3 explicit publisher retirement.
inline Wire pack(const queryrisk::Sample& s,uint64_t kind,uint64_t token) noexcept {
 Wire x;x.w[0]=kind;x.w[1]=token;x.w[2]=s.monotonic_ns;x.w[3]=s.identity.query_start_ns;x.w[4]=s.identity.pid;x.w[5]=s.identity.context;x.w[6]=s.identity.epoch;x.w[7]=s.identity.generation;x.w[8]=uint64_t(s.identity.frontend);x.w[9]=s.identity.native_logic;x.w[10]=s.identity.stage_kind;
 x.w[11]=uint64_t(s.identity.strategy_id.value_or(0));x.w[12]=(s.identity.strategy_id?1:0)|(s.native_available?2:0)|(s.terminal?4:0)|(s.safe_point?8:0)|(s.native_in_search?16:0)|(s.native_in_search.value_or(false)?32:0);
 const std::optional<uint64_t> values[]={s.conflicts,s.decisions,s.propagations,s.process_cpu_ns,s.native_trail_size,s.native_vars};for(size_t i=0;i<6;++i)if(values[i]){x.w[13]|=uint64_t(1)<<i;x.w[14+i]=*values[i];}return x;
}
inline queryrisk::Sample unpack(const Wire& x) noexcept {
 queryrisk::Sample s;s.monotonic_ns=x.w[2];auto& id=s.identity;id.query_start_ns=x.w[3];id.pid=x.w[4];id.context=x.w[5];id.epoch=x.w[6];id.generation=x.w[7];id.frontend=queryrisk::Frontend(x.w[8]);id.native_logic=x.w[9];id.stage_kind=x.w[10];if(x.w[12]&1)id.strategy_id=int64_t(x.w[11]);s.native_available=x.w[12]&2;s.terminal=x.w[12]&4;s.safe_point=x.w[12]&8;if(x.w[12]&16)s.native_in_search=bool(x.w[12]&32);
 std::optional<uint64_t>* values[]={&s.conflicts,&s.decisions,&s.propagations,&s.process_cpu_ns,&s.native_trail_size,&s.native_vars};for(size_t i=0;i<6;++i)if(x.w[13]&(uint64_t(1)<<i))*values[i]=x.w[14+i];return s;
}
inline bool readEvent(const Event& e,uint64_t expected,Wire& w) noexcept {
 const uint64_t a=e.commit.load(std::memory_order_seq_cst);if(a!=expected*2)return false;for(size_t i=0;i<WireWords;++i)w.w[i]=e.words[i].load(std::memory_order_seq_cst);return e.commit.load(std::memory_order_seq_cst)==a;
}
inline void storeEvent(Slot& s,Wire w) noexcept {
 const uint64_t n=s.written.load(std::memory_order_seq_cst)+1;auto& e=s.history[(n-1)%queryrisk::HistoryCapacity];e.commit.store(n*2-1,std::memory_order_seq_cst);for(size_t i=0;i<WireWords;++i)e.words[i].store(w.w[i],std::memory_order_seq_cst);e.commit.store(n*2,std::memory_order_seq_cst);s.written.store(n,std::memory_order_seq_cst);
}
// Reconstruct only real published endpoints. A failed snapshot is unknown,
// never a fabricated retire. Population is deliberately incomplete: native
// publishers are not an authoritative process birth/exit registry.
inline queryrisk::Aggregate aggregate(const SharedHistory& shared,uint64_t now) noexcept {
 queryrisk::Registry registry(shared.query_start);bool transportFault=false;
 for(const auto& slot:shared.slots){const uint64_t pid=slot.pid.load(std::memory_order_seq_cst);if(!pid)continue;const uint64_t token=slot.token.load(std::memory_order_seq_cst);if(!token){transportFault=true;continue;}registry.expect(pid,token);const uint64_t end=slot.written.load(std::memory_order_seq_cst);bool ok=end>0;const uint64_t first=end>queryrisk::HistoryCapacity?end-queryrisk::HistoryCapacity+1:1;
 for(uint64_t n=first;ok&&n<=end;++n){Wire x;ok=readEvent(slot.history[(n-1)%queryrisk::HistoryCapacity],n,x)&&x.w[1]==token&&x.w[4]==pid;if(!ok)break;if(x.w[0]==1)ok=registry.observe(token,unpack(x));else if(x.w[0]==2)ok=registry.invalidate(pid,token);else if(x.w[0]==3)ok=registry.retire(pid,token);else ok=false;}
 if(slot.written.load(std::memory_order_seq_cst)!=end)ok=false;if(!ok){registry.invalidate(pid,token);transportFault=true;}
 }
 auto a=registry.aggregate(now,2*queryrisk::Second,false);if(transportFault||shared.fault.load(std::memory_order_seq_cst))a.capacity_exceeded=true;return a;
}
class Runtime {
 CallGrace call_grace_{};
 ondemandstatic::Pipes static_pipes_;
 ondemandstatic::Shared* static_shared_=nullptr;
 SharedHistory* shared_=nullptr;Models models_;char profile_[65]{};int fd_=-1,logic_=0;bool collect_=false,valid_=false,experimental_binary_=false;uint64_t local_pid_=0,local_slot_=queryrisk::MaxWorkers,last_sample_=0,last_event_=0;bool retired_=false;std::atomic_flag producer_guard_=ATOMIC_FLAG_INIT;
 bool phase_collect_=false;
 bool vector_ready_telemetry_ = false;
 bool forecast_vectors_ = false;
 bool phase_control_=false;
 bool phase_history_ready_=false;
 phase::Model phase_model_{};
 ::steersmt::phasehistory::Journal phase_history_;
 phasehybrid::Settings phase_hybrid_{};
 bool phase_hybrid_packet_ready_=false;

 bool phaseEnabled() const noexcept { return phase_collect_ || phase_control_; }

 static bool anotherTimerEnabled(const char* key) noexcept {
  const char* value=std::getenv(key);
  return value && *value && std::strcmp(value,"0");
 }

 void logHybrid(const char* event, const char* status, uint64_t start, uint64_t at,
                uint64_t capture, uint64_t due, int bin, phasehybrid::Route route) const noexcept {
  bounded::Writer<768> out;
  out.literal("[steersmt-query-phase-hybrid] {\"schema\":\"native_query_phase_hybrid_v1\",\"event\":")
     .quoted(event).literal(",\"status\":").quoted(status)
     .literal(",\"route\":").quoted(route==phasehybrid::Route::Score?"score":
                                     route==phasehybrid::Route::Fallback?"fallback":"none")
     .literal(",\"query_start_ns\":").unsignedInteger(start)
     .literal(",\"pid\":").unsignedInteger(getpid()).literal(",\"input_logic_id\":").unsignedInteger(logic_)
     .literal(",\"score_min_s\":").unsignedInteger(phase_hybrid_.scoreMin)
     .literal(",\"fallback_min_s\":").unsignedInteger(phase_hybrid_.fallbackMin)
     .literal(",\"fallback_floor_s\":").unsignedInteger(phase_hybrid_.fallbackFloor)
     .literal(",\"monotonic_ns\":");
  if(at)out.unsignedInteger(at);else out.literal("null");
  out.literal(",\"capture_monotonic_ns\":");
  if(capture)out.unsignedInteger(capture);else out.literal("null");
  out.literal(",\"due_monotonic_ns\":");
  if(due)out.unsignedInteger(due);else out.literal("null");
  out.literal(",\"nominal_landmark_s\":");
  if(bin>=0)out.unsignedInteger(Landmarks[size_t(bin)]);else out.literal("null");
  out.literal("}");
  (void)out.writeLine(fd_);
 }

 void recordHybridCapture(uint64_t capture, size_t bin, bool positive) noexcept {
  const uint64_t start=shared_->query_start;
  const uint64_t at=::steersmt::attribution::monotonicNs();
  if(at<capture || shared_->fault.load())return;
  const uint64_t elapsed=capture-start, evaluated=at-start;
  const auto nominal=Landmarks[bin];
  if(positive && phasehybrid::scoreDue(phase_hybrid_,nominal,elapsed,evaluated)
      && latchFirstRecommendation(*shared_,capture)) {
   traceRecommendation(capture,phasehybrid::Grace);
   logHybrid("score_latched","met_packet_threshold",start,at,capture,capture+phasehybrid::Grace,
             int(bin),phasehybrid::Route::Score);
  }
  if(phasehybrid::fallbackCapture(phase_hybrid_,nominal,elapsed,evaluated)
      && shared_->hybrid.rememberAvailability(elapsed)) {
   logHybrid("fallback_latched","valid_phase_capture",start,at,capture,
             start+phasehybrid::fallbackDue(phase_hybrid_,elapsed),int(bin),phasehybrid::Route::Fallback);
  }
 }

 void logPhase(uint64_t now, size_t bin, const queryrisk::Aggregate& aggregate,
               const ::steersmt::phasehistory::Snapshot& history,
               const ::steersmt::riskphase::PublisherVector& publisher,
               const std::optional<phase::Decision>& decision) noexcept {
  bounded::Writer<3072> out;
  out.literal("[steersmt-query-risk-phase] {\"schema\":\"native_query_phase_risk_vector_v1\",\"mode\":")
     .quoted(phase_collect_ ? "observe" : "experimental_control")
     .literal(",\"artifact_calibration\":\"UNVALIDATED\"")
     .literal(",\"query_start_ns\":").unsignedInteger(shared_->query_start)
     .literal(",\"monotonic_ns\":").unsignedInteger(now)
     .literal(",\"elapsed_ns\":").unsignedInteger(now - shared_->query_start)
     .literal(",\"nominal_landmark_s\":").unsignedInteger(Landmarks[bin])
     .literal(",\"pid\":").unsignedInteger(getpid())
     .literal(",\"input_logic_id\":").unsignedInteger(logic_)
     .literal(",\"history_prefix_complete\":").bytes(history.complete ? "true" : "false", history.complete ? 4 : 5)
     .literal(",\"publisher_identity_complete\":").bytes(publisher.complete ? "true" : "false", publisher.complete ? 4 : 5)
     .literal(",\"native_capacity_fault\":").bytes(aggregate.capacity_exceeded ? "true" : "false", aggregate.capacity_exceeded ? 4 : 5)
     .literal(",\"history_extras\":[");
  for (size_t i = 0; i < history.extras.size(); ++i) {
   if (i) out.literal(",");
   if (history.extras[i]) out.real(*history.extras[i]); else out.literal("null");
  }
  out.literal("],\"publisher_extras\":[");
  for (size_t i = 0; i < publisher.values.size(); ++i) {
   if (i) out.literal(",");
   if (publisher.values[i]) out.real(*publisher.values[i]); else out.literal("null");
  }
  out.literal("],\"phase_score\":");
  if (decision) out.real(decision->probability); else out.literal("null");
  out.literal(",\"phase_threshold\":");
  if (decision) out.real(decision->threshold); else out.literal("null");
  out.literal(",\"recommendation_latched_ns\":").unsignedInteger(shared_->recommended_ns.load())
     .literal("}");
  (void)out.writeLine(fd_);
 }
 Slot* slot() noexcept {const uint64_t pid=uint64_t(getpid());if(local_pid_!=pid){local_pid_=pid;local_slot_=queryrisk::MaxWorkers;last_sample_=last_event_=0;retired_=false;}if(!shared_)return nullptr;if(local_slot_<queryrisk::MaxWorkers)return &shared_->slots[local_slot_];for(size_t i=0;i<queryrisk::MaxWorkers;++i){auto& s=shared_->slots[i];uint64_t empty=0;if(s.pid.compare_exchange_strong(empty,pid)){local_slot_=i;uint64_t zero=0;s.token.compare_exchange_strong(zero,i+1);return &s;}}shared_->fault.store(1);return nullptr;}
 void event(queryrisk::Sample sample,uint64_t kind) noexcept {
  if(producer_guard_.test_and_set(std::memory_order_acquire)){if(shared_)shared_->fault.store(1);return;}
  struct Unlock{std::atomic_flag& x;~Unlock(){x.clear(std::memory_order_release);}} unlock{producer_guard_};
  if(kind!=1&&(local_pid_!=uint64_t(getpid())||local_slot_==queryrisk::MaxWorkers))return;
  auto* s=slot();if(!s)return;uint64_t empty=0;if(!s->writer.compare_exchange_strong(empty,1)){shared_->fault.store(1);return;}
  if(retired_||sample.monotonic_ns<last_event_||(kind==1&&sample.monotonic_ns<=last_sample_)||sample.identity.query_start_ns!=shared_->query_start||sample.identity.pid!=uint64_t(getpid())){shared_->fault.store(1);s->writer.store(0);return;}
  if(kind==1)last_sample_=sample.monotonic_ns;last_event_=sample.monotonic_ns;if(kind==3)retired_=true;storeEvent(*s,pack(sample,kind,s->token.load()));s->writer.store(0,std::memory_order_seq_cst);
 }

 void forecastVector(uint64_t capture) noexcept {
  if (!forecast_vectors_ || capture < shared_->query_start) return;
  constexpr uint64_t first = 30 * queryrisk::Second;
  constexpr uint64_t width = 5 * queryrisk::Second;
  constexpr uint64_t cutoff = 360 * queryrisk::Second;
  const uint64_t elapsed = capture - shared_->query_start;
  if (elapsed < first || elapsed > cutoff) return;

  // Claim only the newest due slot. Earlier slots are never backfilled.
  const uint64_t slot = 1 + (elapsed - first) / width;
  auto previous = shared_->forecast_slot.load(std::memory_order_seq_cst);
  do {
   if (previous >= slot) return;
  } while (!shared_->forecast_slot.compare_exchange_weak(previous, slot, std::memory_order_seq_cst));

  const auto aggregate_features = aggregate(*shared_, capture);
  const auto values = queryrisk::features(aggregate_features);
  const uint64_t ready = ::steersmt::attribution::monotonicNs();
  if (ready < capture || ready - shared_->query_start > cutoff) return;
  bounded::Writer<2304> out;
  out.literal("[steersmt-forecast-v6] {\"schema\":\"cvc5_native_timeout_forecast_vector_v6\",\"mode\":\"observe\",\"provider_calls\":0")
     .literal(",\"query_start_ns\":").unsignedInteger(shared_->query_start)
     .literal(",\"capture_ns\":").unsignedInteger(capture)
     .literal(",\"ready_ns\":").unsignedInteger(ready)
     .literal(",\"nominal_s\":").unsignedInteger(30+5*(slot-1))
     .literal(",\"publisher_pid\":").unsignedInteger(getpid())
     .literal(",\"input_logic_id\":").unsignedInteger(logic_)
     .literal(",\"host_profile_sha256\":").quoted(profile_)
     .literal(",\"capacity_or_identity_fault\":").bytes(aggregate_features.capacity_exceeded?"true":"false",aggregate_features.capacity_exceeded?4:5)
     .literal(",\"features\":[");
  for (size_t k=0; k<values.size(); ++k) {
   if (k) out.literal(",");
   if (values[k]) out.real(*values[k]); else out.literal("null");
  }
  out.literal("]}");
  (void)out.writeLine(fd_);
 }

 void logVector(uint64_t now,size_t i,const queryrisk::Aggregate& a,
     const queryrisk::Decision& d,bool skipped,bool actualTimeCovered) noexcept {
  bounded::Writer<4096> o;
  const uint64_t actual=now-shared_->query_start;
  o.literal("[steersmt-query-risk] {\"schema\":\"native_query_risk_vector_v3\",\"publisher_contract\":").quoted(PublisherContract)
    .literal(",\"capture_time_contract\":").quoted(TimeContract)
    .literal(",\"landmarks_s\":");
  writeLandmarks(o);
  o.literal(",\"host_profile_sha256\":").quoted(profile_).literal(",\"core_sha256\":").quoted(CoreSha)
    .literal(",\"feature_schema\":").unsignedInteger(queryrisk::FeatureSchema)
    .literal(",\"target\":").quoted(Target).literal(",\"mode\":").quoted(collect_?"collect":(phase_control_?"experimental_phase_control":(experimental_binary_?"experimental_binary_control":"control")))
    .literal(",\"api_calls_in_collection\":0,\"pid\":").unsignedInteger(getpid())
    .literal(",\"query_start_ns\":").unsignedInteger(shared_->query_start)
    .literal(",\"monotonic_ns\":").unsignedInteger(now).literal(",\"elapsed_ns\":").unsignedInteger(actual)
    .literal(",\"nominal_landmark_s\":").unsignedInteger(Landmarks[i])
    .literal(",\"scheduled_elapsed_ns\":").unsignedInteger(uint64_t(Landmarks[i])*queryrisk::Second)
    .literal(",\"capture_status\":").quoted(skipped?"skipped_superseded_by_latest_due":"captured_latest_due")
    .literal(",\"aggregation_performed\":").bytes(skipped?"false":"true",skipped?5:4)
    .literal(",\"actual_elapsed_log1p_s\":");
  if(skipped)o.literal("null");else o.real(std::log1p(double(actual)/double(queryrisk::Second)));
  o.literal(",\"actual_time_covered_by_model\":").bytes(actualTimeCovered?"true":"false",actualTimeCovered?4:5)
    .literal(",\"population_complete\":false,\"capacity_or_identity_fault\":").bytes(a.capacity_exceeded?"true":"false",a.capacity_exceeded?4:5)
    .literal(",\"input_logic_id\":").unsignedInteger(logic_).literal(",\"features\":[");
  const auto x=queryrisk::features(a);
  for(size_t k=0;k<x.size();++k){if(k)o.literal(",");if(!skipped&&x[k])o.real(*x[k]);else o.literal("null");}
  o.literal("],\"missing\":[");
  for(size_t k=0;k<x.size();++k){if(k)o.literal(",");o.bytes(!skipped&&x[k]?"false":"true",!skipped&&x[k]?5:4);}
  const bool modelValid=models_.valid||(phase_control_&&phase_model_.valid());
  o.literal("],\"model_valid\":").bytes(modelValid?"true":"false",modelValid?4:5).literal(",\"score\":");

  if(d.score&&!skipped)o.real(*d.score);else o.literal("null");
  o.literal(",\"recommendation_latched_ns\":").unsignedInteger(shared_->recommended_ns.load());
  if(experimental_binary_||phase_control_)o.literal(",\"actual_profile_calibration\":\"UNVALIDATED\",\"experimental_numeric_transport\":true");
  o.literal("}");
  const bool vectorWritten = o.writeLine(fd_);
  if (vector_ready_telemetry_ && !skipped && vectorWritten) {
   // The sampled time above is supplied before aggregation. This observation
   // is taken only after the complete vector has been written.
   timespec completed{};
   if (clock_gettime(CLOCK_MONOTONIC, &completed) == 0
       && completed.tv_sec >= 0 && completed.tv_nsec >= 0
       && completed.tv_nsec < long(queryrisk::Second)) {
    const uint64_t ready =
        uint64_t(completed.tv_sec) * queryrisk::Second + uint64_t(completed.tv_nsec);
    if (ready >= now && ready - shared_->query_start <= 600 * queryrisk::Second) {
     bounded::Writer<768> witness;
     witness.literal("[steersmt-query-risk-vector-ready] {\"schema\":\"native_query_risk_vector_ready_v1\"")
            .literal(",\"query_start_ns\":").unsignedInteger(shared_->query_start)
            .literal(",\"pid\":").unsignedInteger(getpid())
            .literal(",\"input_logic_id\":").unsignedInteger(logic_)
            .literal(",\"nominal_landmark_s\":").unsignedInteger(Landmarks[i])
            .literal(",\"capture_monotonic_ns\":").unsignedInteger(now)
            .literal(",\"vector_ready_monotonic_ns\":").unsignedInteger(ready)
            .literal("}");
     (void)witness.writeLine(fd_);
    }
   }
  }
 }
 void logStatic(const char* event,uint64_t at,uint64_t capture,int bin) noexcept {
  if(!shared_||at<shared_->query_start||!at)return;
  bounded::Writer<512> out;
  out.literal("[steersmt-ondemand-static] {\"schema\":\"native_ondemand_static_v1\",\"event\":").quoted(event)
     .literal(",\"query_start_ns\":").unsignedInteger(shared_->query_start)
     .literal(",\"monotonic_ns\":").unsignedInteger(at)
     .literal(",\"elapsed_ns\":").unsignedInteger(at-shared_->query_start)
     .literal(",\"capture_monotonic_ns\":");
  if(capture)out.unsignedInteger(capture);else out.literal("null");
  out.literal(",\"nominal_landmark_s\":");
  if(bin>=0)out.unsignedInteger(Landmarks[size_t(bin)]);else out.literal("null");
  out.literal("}");
  (void)out.writeLine(fd_);
 }
 void traceRecommendation(uint64_t basis,uint64_t grace) const noexcept {
  if(!::steersmt::attribution::enabled())return;
  const auto diagnostic=::steersmt::attribution::context();
  (void)::steersmt::attribution::emit(
      ::steersmt::attribution::Event::RECOMMENDATION_LATCHED,diagnostic.backend,
      shared_->query_start,getpid(),-1,-1,::steersmt::attribution::Side::Unknown,
      -1,::steersmt::attribution::Verdict::Unknown,-1,fd_,0,-1,basis,grace);
 }
 void traceRecommendation(uint64_t basis) const noexcept {traceRecommendation(basis,call_grace_.nanoseconds);}
 bool phaseLraStaticAllowed() const noexcept {
  return phase_control_ && phase_model_.valid()
      && phase_model_.variant() == phase::Variant::Publisher
      && logic_ == logicId("QF_LRA");
 }
 void initializeStatic() noexcept {
  const char* mode=std::getenv("CVC5_STEER_ONDEMAND_STATIC");
  if(!mode||!*mode||!std::strcmp(mode,"0"))return;
  if(!std::strcmp(mode,"1")&&((experimental_binary_&&models_.valid)||phaseLraStaticAllowed())&&call_grace_.nanoseconds==ondemandstatic::Grace) {
   static_pipes_=ondemandstatic::Pipes::fromInherited(std::getenv("CVC5_STEER_STATIC_SIGNAL_FD"),
                                                      std::getenv("CVC5_STEER_STATIC_REPLY_FD"));
   if(static_pipes_.valid()) {
    void* memory=mmap(nullptr,sizeof(ondemandstatic::Shared),PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);
    if(memory!=MAP_FAILED) {
     static_shared_=new(memory)ondemandstatic::Shared;
     return;
    }
   }
  }
  logStatic("configuration_rejected",ondemandstatic::monotonicNs(),0,-1);
 }
 uint64_t pollStaticBeforeScore(uint64_t capture,size_t bin) noexcept {
  if(!static_shared_||shared_->recommended_ns.load(std::memory_order_seq_cst)
      ||shared_->fault.load(std::memory_order_seq_cst)
      ||!ondemandstatic::withinWindow(shared_->query_start,capture)
      ||(bin>0&&!static_shared_->completedThrough(unsigned(bin-1))))return 0;
  const auto observed=static_shared_->poll(static_pipes_.reply,capture);
  switch(observed.terminal) {
   case ondemandstatic::Reply::Qualified: logStatic("reply_qualified",observed.received,capture,int(bin));break;
   case ondemandstatic::Reply::Rejected: logStatic("reply_rejected",observed.received,capture,int(bin));break;
   case ondemandstatic::Reply::Invalid: logStatic("reply_invalid",observed.received,capture,int(bin));break;
   case ondemandstatic::Reply::Eof: logStatic("reply_eof",observed.received,capture,int(bin));break;
   default: break;
  }
  return static_shared_->ready_ns.load(std::memory_order_seq_cst);
 }
 void afterStaticScore(uint64_t capture,size_t bin,uint64_t readyBeforeScore,bool low) noexcept {
  auto& stat=*static_shared_;
  stat.commit(uint64_t(1)<<bin);
  if(!low||!stat.completedThrough(unsigned(bin))||shared_->recommended_ns.load(std::memory_order_seq_cst)
      ||shared_->fault.load(std::memory_order_seq_cst)||stat.static_ns.load(std::memory_order_seq_cst))return;
  const uint64_t at=ondemandstatic::monotonicNs();
  if(at<capture||!ondemandstatic::withinWindow(shared_->query_start,at))return;
  if(!stat.signal_capture.load(std::memory_order_seq_cst)) {
   if(!stat.canSignal(capture))return;
   if(shared_->recommended_ns.load(std::memory_order_seq_cst)||shared_->fault.load(std::memory_order_seq_cst))return;
   const bool sent=ondemandstatic::signalOnce(static_pipes_.signal);
   const uint64_t emitted=ondemandstatic::monotonicNs();
   if(sent&&emitted>=at) {
    logStatic("signal_sent",emitted,capture,int(bin));
    stat.signal_ns.store(emitted,std::memory_order_seq_cst);
   } else {
    logStatic("signal_failed",emitted,capture,int(bin));
   }
   return;
  }
  if(ondemandstatic::selectStatic(stat,shared_->recommended_ns,shared_->query_start,unsigned(bin),capture,readyBeforeScore,at)) {
   if(phaseLraStaticAllowed()&&!latchFirstRecommendation(*shared_,at))return;
   traceRecommendation(at);
   logStatic("static_recommendation_latched",at,capture,int(bin));
  }
 }
 public:
 void initialize(uint64_t start,int fd,const char* input,double budget=600) noexcept {
  if(!configured()||shared_)return;bounded::ScopedEnvironment preserve;fd_=fd;const char* mode=std::getenv("CVC5_STEER_TIMEOUT_RISK");
  phase_collect_=mode&&!std::strcmp(mode,"experimental_phase_collect");
  phase_control_=mode&&!std::strcmp(mode,"experimental_phase_control");
  collect_=(mode&&!std::strcmp(mode,"collect"))||phase_collect_;const bool control=mode&&!std::strcmp(mode,"control");experimental_binary_=mode&&!std::strcmp(mode,"experimental_binary_control");logic_=logicId(input);const char* profile=std::getenv("CVC5_STEER_RISK_HOST_PROFILE_SHA256");const char* old=std::getenv("CVC5_STEER_TIME_ONLY_CONTROL");const char* raw=std::getenv("CVC5_STEER_TIMEOUT_PREDICTION_PROBE");const char* hostMode=std::getenv("CVC5_STEER_MODE");const char* llm=std::getenv("CVC5_LLM_ENABLE");
  const char* dense = std::getenv("CVC5_STEER_TIMEOUT_FORECAST_V6");
  forecast_vectors_ = phase_collect_ && hostMode && !std::strcmp(hostMode, "shadow")
      && llm && !std::strcmp(llm, "0") && dense && !std::strcmp(dense, "1")
      && logic_ >= 1 && logic_ <= 4;
  const char* readyTelemetry = std::getenv("CVC5_STEER_RISK_VECTOR_READY_TELEMETRY");
  vector_ready_telemetry_ = phase_collect_ && hostMode && !std::strcmp(hostMode, "shadow")
      && llm && !std::strcmp(llm, "0") && readyTelemetry && !std::strcmp(readyTelemetry, "1");
  const auto hybrid=phaseHybridEnv();
  phase_hybrid_=phasehybrid::parse(hybrid.present(),logic_>=1&&logic_<=4&&logicId(hybrid.logic)==logic_,
                                 hybrid.scoreMin,hybrid.fallbackMin,hybrid.fallbackFloor,Landmarks);
  if(phase_hybrid_.configured && (!phase_hybrid_.valid || !phase_control_
      || !start || start>UINT64_MAX-phasehybrid::Limit
      || anotherTimerEnabled("CVC5_STEER_ONDEMAND_STATIC") || anotherTimerEnabled("CVC5_STEER_MIN_QUERY_CALL_S")
      || anotherTimerEnabled("CVC5_STEER_NIA_SMT_ONLY"))) {
   logHybrid("configured","hold_configuration_binding_invalid",start,::steersmt::attribution::monotonicNs(),0,0,-1,
             phasehybrid::Route::None);
   return;
  }
  if(!start||budget!=600||!logic_||!isSha(profile)||(old&&*old&&std::strcmp(old,"0"))||(raw&&*raw&&std::strcmp(raw,"0"))||(!collect_&&!control&&!experimental_binary_&&!phase_control_)||((control||experimental_binary_||phase_control_)&&(!llm||std::strcmp(llm,"1")))||(collect_&&llm&&!std::strcmp(llm,"1"))||!hostMode||std::strcmp(hostMode,collect_?"shadow":"async")){bounded::Writer<512> out;out.literal("[steersmt-query-risk-config] {\"schema\":\"native_query_risk_config_v3\",\"configured\":true,\"status\":\"hold_configuration_binding_invalid\",\"api_calls\":0,\"landmarks_s\":");writeLandmarks(out);if(experimental_binary_)out.literal(",\"mode\":\"experimental_binary_control\",\"actual_profile_calibration\":\"UNVALIDATED\"");out.literal("}");(void)out.writeLine(fd_);return;}
  call_grace_=parseCallGrace(std::getenv("CVC5_STEER_RISK_CALL_GRACE_S"));
  if(!call_grace_.valid){bounded::Writer<384> out;out.literal("[steersmt-query-risk-config] {\"schema\":\"native_query_risk_call_grace_v1\",\"status\":\"hold_invalid_call_grace\",\"accepted_literals\":[\"0\",\"15\",\"20\"],\"api_calls\":0}");(void)out.writeLine(fd_);return;}
  if(phase_control_&&call_grace_.nanoseconds!=15*queryrisk::Second){
   bounded::Writer<384> status;
   status.literal("[steersmt-query-phase-config] {\"schema\":\"native_query_phase_risk_config_v1\",\"status\":\"hold_grace_binding_mismatch\",\"api_calls\":0}");
   (void)status.writeLine(fd_);
   return;
  }
  std::memcpy(profile_,profile,65);void* p=mmap(nullptr,sizeof(SharedHistory),PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);if(p==MAP_FAILED)return;shared_=new(p)SharedHistory;shared_->query_start=start;valid_=true;
  if(control)models_=loadModel(profile_,std::getenv("CVC5_STEER_RISK_MODEL_FILE"),std::getenv("CVC5_STEER_RISK_MODEL_SHA256"),std::getenv("CVC5_STEER_RISK_CALIBRATION_FILE"),std::getenv("CVC5_STEER_RISK_CALIBRATION_SHA256"));
  // BEGIN explicit experimental immutable numeric control. Old JSON control
  // remains the statement above. No native JSON/path read occurs in this mode.
  if(experimental_binary_){
   numericwire::Binding binding{start,profile_,std::getenv("CVC5_STEER_RISK_BINARY_ACTUAL_SOURCE_SHA256"),std::getenv("CVC5_STEER_RISK_BINARY_ORIGIN_PROFILE_SHA256"),std::getenv("CVC5_STEER_RISK_MODEL_SHA256"),std::getenv("CVC5_STEER_RISK_CALIBRATION_SHA256"),std::getenv("CVC5_STEER_RISK_BINARY_DATASET_SHA256"),std::getenv("CVC5_STEER_RISK_BINARY_VALIDATION_SHA256"),std::getenv("CVC5_STEER_RISK_BINARY_PACKET_SHA256")};
   const auto error=numericwire::load(numericwire::decimalFd(std::getenv("CVC5_STEER_RISK_BINARY_FD")),binding,models_);
   bounded::Writer<1024> message;
   message.literal("[steersmt-numeric-model] {\"schema\":\"native_immutable_numeric_model_admission_v1\",\"mode\":\"experimental_binary_control\",\"actual_profile_calibration\":\"UNVALIDATED\",\"query_start_ns\":").unsignedInteger(start)
    .literal(",\"valid_numeric_origin_parameters\":").bytes(models_.valid?"true":"false",models_.valid?4:5)
    .literal(",\"error\":").quoted(numericwire::errorName(error)).literal(",\"packet_bytes\":").unsignedInteger(numericwire::PacketBytes)
    .literal(",\"production_supported\":false,\"probability_calibration_validated\":false}");
   (void)message.writeLine(fd_);
  }
  // END explicit experimental immutable numeric control.
  if (phaseEnabled()) {
   auto error = numericwire::Error::None;
   if (phase_control_) {
    const numericwire::Binding binding{
        start, profile_, std::getenv("CVC5_STEER_RISK_BINARY_ACTUAL_SOURCE_SHA256"),
        std::getenv("CVC5_STEER_RISK_BINARY_ORIGIN_PROFILE_SHA256"),
        std::getenv("CVC5_STEER_RISK_MODEL_SHA256"),
        std::getenv("CVC5_STEER_RISK_CALIBRATION_SHA256"),
        std::getenv("CVC5_STEER_RISK_BINARY_DATASET_SHA256"),
        std::getenv("CVC5_STEER_RISK_BINARY_VALIDATION_SHA256"),
        std::getenv("CVC5_STEER_PHASE_RISK_PACKET_SHA256")};
    error = phase::load(numericwire::decimalFd(std::getenv("CVC5_STEER_PHASE_RISK_FD")),
                        binding, phase_model_);
   }
   if (phase_collect_ || (phase_model_.valid() && phase_model_.variant() == phase::Variant::History)) {
    phase_history_ready_ = phase_history_.initialize(start, true);
   }
   bounded::Writer<768> status;
   status.literal("[steersmt-query-phase-config] {\"schema\":\"native_query_phase_risk_config_v1\",\"mode\":")
       .quoted(phase_collect_ ? "observe" : "experimental_control")
       .literal(",\"artifact_calibration\":\"UNVALIDATED\",\"query_start_ns\":").unsignedInteger(start)
       .literal(",\"model_valid\":").bytes(phase_model_.valid() ? "true" : "false", phase_model_.valid() ? 4 : 5)
       .literal(",\"model_error\":").quoted(numericwire::errorName(error))
       .literal(",\"history_ready\":").bytes(phase_history_ready_ ? "true" : "false", phase_history_ready_ ? 4 : 5)
       .literal("}");
   (void)status.writeLine(fd_);
  }
  if(phase_hybrid_.enabled()) {
   phase_hybrid_packet_ready_=phase_model_.valid()&&phase_model_.variant()==phase::Variant::Publisher;
   logHybrid("configured",phase_hybrid_packet_ready_?"publisher_packet_ready":"hold_publisher_packet_mismatch",
             start,::steersmt::attribution::monotonicNs(),0,0,-1,phasehybrid::Route::None);
  }
  initializeStatic();
  // BEGIN explicit API0 allocation-only diagnostic; never changes active models_.
  if(collect_){
   const char* diagnostic=std::getenv("CVC5_STEER_API0_DIAGNOSTIC");
   const char* offline=std::getenv("CVC5_STEER_OFFLINE_STUB");
   const char* allocation=std::getenv("CVC5_STEER_API0_MODEL_ALLOCATION_ONLY");
   if(diagnostic&&offline&&allocation&&!std::strcmp(diagnostic,"1")&&!std::strcmp(offline,"1")&&!std::strcmp(allocation,"1")){
    constexpr const char* oldOrigin="222e1d97e178c4a800c5374cc841cd58b5cb2fdcf34403bb2620701ec6ff0714";
    constexpr const char* oldModel="/data0/zb/steersmt-cvc5-stall-20261109/releases/full_TUNE2273_M99_default_reuse33_20261118_v1/0.99/model.json";
    constexpr const char* oldModelSha="6e684a2b694d994c4e36716fd6506647aed09f68f031625aecd8d8cf2d092851";
    constexpr const char* oldReceipt="/data0/zb/steersmt-cvc5-stall-20261109/releases/full_TUNE2273_M99_default_reuse33_20261118_v1/0.99/calibration.json";
    constexpr const char* oldReceiptSha="bb8ceae0427dd88ee86c70882084d181c3c16e9ab753c62a713058f7db662196";
    const char* origin=std::getenv("CVC5_STEER_ALLOCATION_ORIGIN_PROFILE_SHA256");
    const char* modelPath=std::getenv("CVC5_STEER_ALLOCATION_MODEL_FILE");
    const char* modelSha=std::getenv("CVC5_STEER_ALLOCATION_MODEL_SHA256");
    const char* receiptPath=std::getenv("CVC5_STEER_ALLOCATION_RECEIPT_FILE");
    const char* receiptSha=std::getenv("CVC5_STEER_ALLOCATION_RECEIPT_SHA256");
    const bool pinned=origin&&modelPath&&modelSha&&receiptPath&&receiptSha
      &&!std::strcmp(origin,oldOrigin)&&std::strcmp(profile_,oldOrigin)
      &&!std::strcmp(modelPath,oldModel)&&!std::strcmp(modelSha,oldModelSha)
      &&!std::strcmp(receiptPath,oldReceipt)&&!std::strcmp(receiptSha,oldReceiptSha);
    auto clockValue=[](clockid_t id,uint64_t& value) noexcept {
     timespec t{};if(clock_gettime(id,&t)!=0||t.tv_sec<0||t.tv_nsec<0||t.tv_nsec>=1000000000)return false;
     const uint64_t sec=uint64_t(t.tv_sec),nano=uint64_t(t.tv_nsec);
     if(sec>((~uint64_t{0})-nano)/1000000000ULL)return false;
     value=sec*1000000000ULL+nano;return true;
    };
    uint64_t wallBegin=0,wallEnd=0,cpuBegin=0,cpuEnd=0;
    bool wallBeginKnown=false,wallEndKnown=false,cpuBeginKnown=false,cpuEndKnown=false;
    const bool activeBefore=models_.valid;bool attempted=false,validated=false;
    if(pinned&&!activeBefore){
     wallBeginKnown=clockValue(CLOCK_MONOTONIC,wallBegin);cpuBeginKnown=clockValue(CLOCK_PROCESS_CPUTIME_ID,cpuBegin);
     // Reuse the unchanged loader: its two strings/JSON DOMs die at return.
     const Models diagnosticModels=loadModel(origin,modelPath,modelSha,receiptPath,receiptSha);
     cpuEndKnown=clockValue(CLOCK_PROCESS_CPUTIME_ID,cpuEnd);wallEndKnown=clockValue(CLOCK_MONOTONIC,wallEnd);
     attempted=true;validated=diagnosticModels.valid;
    }
    bounded::Writer<4096> out;
    auto optional=[&](bool known,uint64_t value) noexcept {if(known)out.unsignedInteger(value);else out.literal("null");};
    out.literal("[steersmt-model-allocation-only] {\"schema\":\"native_model_allocation_only_api0_v1\",\"pid\":").unsignedInteger(getpid());
    out.literal(",\"query_start_ns\":").unsignedInteger(start).literal(",\"mode\":\"collect\",\"origin_profile_sha256\":").quoted(oldOrigin);
    out.literal(",\"actual_profile_sha256\":").quoted(profile_).literal(",\"actual_profile_calibration\":\"UNVALIDATED\",\"model_sha256\":").quoted(oldModelSha);
    out.literal(",\"receipt_sha256\":").quoted(oldReceiptSha).literal(",\"origin_binding_valid\":").bytes(pinned?"true":"false",pinned?4:5);
    out.literal(",\"load_attempted\":").bytes(attempted?"true":"false",attempted?4:5).literal(",\"origin_M_R_validation_success\":").bytes(validated?"true":"false",validated?4:5);
    out.literal(",\"active_models_false\":").bytes(!activeBefore&&!models_.valid?"true":"false",!activeBefore&&!models_.valid?4:5);
    out.literal(",\"begin_monotonic_ns\":");optional(wallBeginKnown,wallBegin);out.literal(",\"end_monotonic_ns\":");optional(wallEndKnown,wallEnd);
    out.literal(",\"begin_process_cpu_ns\":");optional(cpuBeginKnown,cpuBegin);out.literal(",\"end_process_cpu_ns\":");optional(cpuEndKnown,cpuEnd);
    out.literal(",\"allocation_wall_ns\":");optional(wallBeginKnown&&wallEndKnown&&wallEnd>=wallBegin,wallEnd-wallBegin);
    out.literal(",\"allocation_process_cpu_ns\":");optional(cpuBeginKnown&&cpuEndKnown&&cpuEnd>=cpuBegin,cpuEnd-cpuBegin);
    out.literal(",\"score_used\":false,\"recommendation_latch_written\":false,\"request_started\":false,\"API0_only\":true,\"diagnostic_cost_in_query_budget\":true}");
    (void)out.writeLine(fd_);
   }
  }
  // END explicit API0 allocation-only diagnostic.
  bounded::Writer<1024> out;out.literal("[steersmt-query-risk-config] {\"schema\":\"native_query_risk_config_v3\",\"configured\":true,\"status\":").quoted(collect_?"collect_api0":(experimental_binary_?(models_.valid?"experimental_binary_control_numeric_ready":"hold_experimental_binary_numeric_rejected"):(phase_control_?(phase_model_.valid()?"experimental_phase_numeric_ready":"hold_experimental_phase_numeric_rejected"):(models_.valid?"calibrated_control":"hold_missing_or_rejected_calibration")))).literal(",\"host_profile_sha256\":").quoted(profile_).literal(",\"publisher_contract\":").quoted(PublisherContract).literal(",\"capture_time_contract\":").quoted(TimeContract).literal(",\"landmarks_s\":");writeLandmarks(out);if(experimental_binary_)out.literal(",\"mode\":\"experimental_binary_control\",\"actual_profile_calibration\":\"UNVALIDATED\"");out.literal(",\"shared_bytes\":").unsignedInteger(sizeof(SharedHistory)).literal(",\"api_calls_at_initialization\":0}");(void)out.writeLine(fd_);
  if(call_grace_.nanoseconds){bounded::Writer<384> grace;grace.literal("[steersmt-query-risk-call-grace] {\"schema\":\"native_query_risk_call_grace_v1\",\"grace_ns\":").unsignedInteger(call_grace_.nanoseconds).literal(",\"basis\":\"shared_first_positive_capture_latch\",\"completion_cancel_only\":true,\"fresh_recheck\":false,\"api_calls_at_configuration\":0}");(void)grace.writeLine(fd_);}
 }
 bool collecting()const noexcept{return collect_;}
 bool ready()const noexcept{return valid_&&shared_;}
 void phaseFrontendEntry(uint64_t callback_ns, const char* frontend, const void* context,
                         uint64_t epoch, uint64_t generation, uint64_t sequence,
                         const char* stage) noexcept {
  if (!ready() || !phaseEnabled()) return;
  namespace publisher = ::steersmt::riskphase;
  const uint64_t pid = getpid();
  const auto frontend_kind = publisher::publisherFront(frontend);
  const auto stage_kind = publisher::publisherStage(stage);
  publisher::publisherRecord().enter(
      {pid, reinterpret_cast<uintptr_t>(context), epoch, generation, shared_->query_start,
       frontend_kind, stage_kind}, callback_ns);
  if (phase_history_ready_) {
   (void)phase_history_.enter(pid, shared_->query_start, reinterpret_cast<uintptr_t>(context), callback_ns,
                              static_cast<::steersmt::phasehistory::StageKind>(stage_kind),
                              static_cast<::steersmt::phasehistory::Frontend>(frontend_kind), sequence);
  }
 }
 void phaseStageEntry(uint64_t callback_ns, uint64_t sequence, const char* reason) noexcept {
  if (!ready() || !phase_history_ready_) return;
  using Stage = ::steersmt::phasehistory::StageKind;
  Stage stage;
  if (std::strcmp(reason, "finite_native_stage_entry") == 0) stage = Stage::Finite;
  else if (std::strcmp(reason, "unbounded_native_stage_entry") == 0) stage = Stage::Unbounded;
  else return;
  (void)phase_history_.stage_entry(getpid(), shared_->query_start, callback_ns, stage, sequence);
 }
 bool wantsPhasePublisherContext() const noexcept {
  return phase_collect_ || (phase_control_ && phase_model_.valid()
                            && phase_model_.variant() == phase::Variant::Publisher);
 }
 void publish(const timeoutprobe::Sample& raw,
              std::optional<uint64_t> publisher_context = std::nullopt) noexcept {
  if(!ready())return;
  ::steersmt::attribution::bind(::steersmt::attribution::backendFromName(raw.frontend),
      shared_->query_start,getpid(),-1,fd_);
  bounded::ScopedEnvironment preserve;queryrisk::Sample s;s.identity={raw.query_start_ns,raw.identity.pid,raw.identity.context,raw.identity.epoch,raw.identity.generation,front(raw.frontend),logicTag(raw.native_logic),stageTag(raw.stage_kind),raw.strategy_id>=0?std::optional<int64_t>(raw.strategy_id):std::nullopt};s.monotonic_ns=raw.monotonic_ns;s.native_available=raw.native_available;s.terminal=raw.terminal;s.safe_point=raw.safe_point;s.native_in_search=raw.native_in_search;s.conflicts=raw.conflicts;s.decisions=raw.decisions;s.propagations=raw.propagations;s.native_trail_size=raw.native_trail_size;s.native_vars=raw.native_vars;timespec cpu{};if(clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&cpu)==0)s.process_cpu_ns=uint64_t(cpu.tv_sec)*queryrisk::Second+cpu.tv_nsec;
  event(s,1);
  if (!raw.terminal && raw.native_available && raw.native_in_search.value_or(false))
   forecastVector(raw.monotonic_ns);
  landmark(raw.monotonic_ns,!raw.terminal, phaseEnabled()?&raw:nullptr,
                      publisher_context.value_or(raw.identity.context));
 }
 void invalidate(uint64_t now) noexcept {if(!ready())return;if(phaseEnabled())::steersmt::riskphase::publisherRecord().invalidate();queryrisk::Sample s;s.identity.pid=getpid();s.identity.query_start_ns=shared_->query_start;s.monotonic_ns=now;event(s,2);}
 // Call only from an authoritative publisher-exit hook. No timeout/terminal/
 // context switch invokes this; current cvc5 integration has no such exit hook.
 void retire(uint64_t now) noexcept {if(!ready())return;queryrisk::Sample s;s.identity.pid=getpid();s.identity.query_start_ns=shared_->query_start;s.monotonic_ns=now;event(s,3);}
 void landmark(uint64_t now,bool allowStatic=true,const timeoutprobe::Sample* publisher_sample=nullptr,
               uint64_t publisher_context=0) noexcept {
  if(!ready()||now<shared_->query_start)return;
  const uint64_t actual=now-shared_->query_start;
  const auto claim=claimLatestDue(shared_->landmarks,actual);
  // Never apply today's vector to an earlier missed scheduled time.
  for(size_t i=0;i<Landmarks.size();++i)if(claim.skipped_mask&(uint64_t(1)<<i))
    logVector(now,i,queryrisk::Aggregate{},queryrisk::Decision{},true,false);
  if(static_shared_)static_shared_->commit(claim.skipped_mask);
  if(!claim.capture)return;
  const size_t i=size_t(claim.bin);
  const uint64_t staticReady=static_shared_&&allowStatic?pollStaticBeforeScore(now,i):0;
  const auto a=aggregate(*shared_,now);
  queryrisk::Decision d;bool covered=false,staticLow=false;
  if(models_.valid){const auto& p=models_.rows[logic_-1][i];covered=coversActualTime(p,i,actual);
    d=evaluateTimed(a,p,i,actual,queryrisk::Admission{});
    // Empty Admission still computes a score, but it does not classify the
    // threshold reason. Strictly compare the existing numeric decision.
    if(static_shared_&&allowStatic)
      staticLow=covered&&d.score&&std::isfinite(*d.score)&&*d.score<p.core.threshold&&!a.capacity_exceeded;
    if(!collect_&&covered&&d.score&&*d.score>=p.core.threshold&&!a.capacity_exceeded) {
      if(latchFirstRecommendation(*shared_,now))traceRecommendation(now);
    }
  }
  if (phaseEnabled()) {
   namespace publisher = ::steersmt::riskphase;
   const bool history_needed = phase_collect_ || (phase_control_ && phase_model_.valid()
                               && phase_model_.variant() == phase::Variant::History && i < 2);
   const bool publisher_needed = wantsPhasePublisherContext();
   ::steersmt::phasehistory::Snapshot history;
   if (history_needed && phase_history_ready_) history = phase_history_.snapshot(now);
   publisher::PublisherVector context;
   if (publisher_needed && publisher_sample && publisher_context) {
    const auto& raw = *publisher_sample;
    context = publisher::publisherRecord().at(
        {raw.identity.pid, publisher_context, raw.identity.epoch, raw.identity.generation, raw.query_start_ns,
         publisher::publisherFront(raw.frontend), publisher::publisherStage(raw.stage_kind)}, now);
   }
   std::optional<phase::Decision> result;
   if (phase_control_ && phase_model_.valid() && (!phase_hybrid_.enabled() || phase_hybrid_packet_ready_)
       && !a.capacity_exceeded
       && publisher_sample && !publisher_sample->terminal && actual <= 495*queryrisk::Second) {
    phase::Supplement supplement{};
    if (phase_model_.variant() == phase::Variant::History && history.complete) supplement = history.extras;
    if (phase_model_.variant() == phase::Variant::Publisher && context.complete) {
     for (size_t j = 0; j < context.values.size(); ++j) supplement[j] = context.values[j];
    }
    result = phase::score(phase_model_, Landmarks[i], actual, logic_, queryrisk::features(a), supplement);
    if (result) {
     d.score = result->probability;
     covered = true;
     if (static_shared_ && allowStatic && phaseLraStaticAllowed()) {
      staticLow = std::isfinite(result->probability)
          && result->probability < result->threshold;
     }
     if(phase_hybrid_.enabled())recordHybridCapture(now,i,result->recommend());
     else if (result->recommend() && latchFirstRecommendation(*shared_, now)) traceRecommendation(now);
    }
   }
   logPhase(now, i, a, history, context, result);
  }
  logVector(now,i,a,d,false,covered);
  if(static_shared_)afterStaticScore(now,i,staticReady,staticLow);
 }
 bool due(uint64_t now)const noexcept {
  if(!ready()||collect_||(!models_.valid&&!(phase_control_&&phase_model_.valid()))||shared_->fault.load())return false;
  uint64_t t=static_shared_&&!phaseLraStaticAllowed()
      ?ondemandstatic::recommendation(shared_->recommended_ns,*static_shared_)
      :shared_->recommended_ns.load(std::memory_order_seq_cst);
  uint64_t grace=call_grace_.nanoseconds;
  phasehybrid::Decision hybridDecision;
  if(phase_hybrid_.enabled()) {
   if(!phase_hybrid_packet_ready_||now<shared_->query_start)return false;
   const uint64_t start=shared_->query_start;
   hybridDecision=shared_->hybrid.selectDue(phase_hybrid_,t>=start?t-start:0,now-start);
   if(hybridDecision.route==phasehybrid::Route::None)return false;
   t=start+hybridDecision.capture;
   grace=hybridDecision.due-hybridDecision.capture;
  }
  const bool result=call_grace_.valid&&callGraceDue(t,now,grace);
  if(result&&(phase_hybrid_.enabled()||::steersmt::attribution::enabled())) {
   uint64_t empty=0;
   if(shared_->attribution_due_pid.compare_exchange_strong(empty,uint64_t(getpid()),std::memory_order_relaxed)) {
    if(phase_hybrid_.enabled()) {
     if(hybridDecision.route==phasehybrid::Route::Fallback)traceRecommendation(t,grace);
     logHybrid("due","original_gate_may_admit",shared_->query_start,now,t,t+grace,
               latestDueBin(hybridDecision.capture),hybridDecision.route);
    }
    const auto diagnostic=::steersmt::attribution::context();
    (void)::steersmt::attribution::emit(::steersmt::attribution::Event::HELPER_DUE,
        diagnostic.backend,shared_->query_start,getpid(),-1,-1,::steersmt::attribution::Side::Unknown,
        -1,::steersmt::attribution::Verdict::Unknown,-1,fd_,0,-1,t,grace);
   }
  }
  return result;
 }
 const SharedHistory* history()const noexcept{return shared_;}
};
inline Runtime& runtime(){static Runtime instance;return instance;}
} // namespace steersmt::nativerisk
#endif
