#ifndef STEERSMT_ANALYSIS_ONLY_COARSE_LRA_GATE_V1_H
#define STEERSMT_ANALYSIS_ONLY_COARSE_LRA_GATE_V1_H
// Isolated prototype, not a production/native interface or a solver.
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace steersmt::lracoarse {
// CPP-private profile parameters. Legacy is the unchanged default; no native
// solver, shared request state or snapshot layout contains this type.
enum class Profile : uint8_t { Legacy, Late40 };
struct Parameters {uint64_t window_ns,reference_conflicts;double rate_ratio;};
constexpr Parameters parameters(Profile p) noexcept {
  return p==Profile::Late40?Parameters{40000000000ULL,8,.5}
                           :Parameters{20000000000ULL,32,.25};
}
enum class Frontend : uint8_t { Unknown, MiniSatSmt, Unsupported };
enum class Logic : uint8_t { Unknown, QfLra, QfLira, Unsupported };
enum class Stage : uint8_t { Unknown, Finite, Unbounded };
struct Identity {
  uint64_t pid, context, epoch, generation;
  int64_t strategy;
  Frontend frontend;
  Logic native_logic;
  Stage stage;
};
inline bool same(const Identity& a,const Identity& b) noexcept {
  return a.pid==b.pid&&a.context==b.context&&a.epoch==b.epoch&&a.generation==b.generation
      &&a.strategy==b.strategy&&a.frontend==b.frontend&&a.native_logic==b.native_logic&&a.stage==b.stage;
}
enum Known : uint32_t { Wall=1,CPU=2,Conflicts=4,Decisions=8,Atoms=16,Propagation=32,Trail=64,Safe=128 };
struct Observation {
  Identity identity;
  uint64_t wall_ns,cpu_ns,conflicts,decisions,propagations,atoms,trail_hash,trail_size,source_line;
  double elapsed_s,global_remaining_s,stage_remaining_s,effective_remaining_s;
  uint32_t known;
  bool original_lra,schema_supported,admission_known,evaluated,admitted,native_available,identity_bound,safe;
  bool stage_remaining_present,global_claim_known,globally_claimed,legacy_known,legacy_eligible;
};
struct Endpoint {
  uint64_t wall_ns,cpu_ns,conflicts,decisions,atoms,source_line;
  double elapsed_s,effective_remaining_s;
  bool safe;
};
struct Window {
  Endpoint from,to;
  uint64_t conflicts,decisions;
  double cpu_s,wall_s,conflict_rate,decision_rate,max_logged_gap_s,repeat_fraction;
  uint32_t trail_samples;
  bool repeat_known;
};
enum class Reason : uint8_t {
  NotAdmitted,UnsupportedSample,UnknownIdentity,UnknownLogic,UnknownNative,UnknownStrategy,
  OutsideAdmission,InvalidClock,UnknownAtoms,NoAtoms,UnknownBudget,InsufficientBudget,CounterRegression,
  Unsafe,Warmup,MissingWindows,ReferenceConflicts,NoRateDrop,NoSecondary,LegacyPriority,Eligible,
  UnknownGlobalClaim,AlreadyClaimed,UnknownLegacy,CapacityUnknown
};
struct Decision {
  Reason reason;
  bool unknown,mature,primary,eligible,windows_available;
  std::array<Window,3> windows;
  std::array<double,2> conflict_ratios,decision_ratios;
  std::array<bool,2> decision_ratio_known,secondary;
};
inline const char* reasonName(Reason r,Profile profile=Profile::Legacy) noexcept {
  switch(r) {
    case Reason::NotAdmitted:return "terminal_or_nonadmitted_not_used";
    case Reason::UnsupportedSample:return "reset:unsupported_sample";
    case Reason::UnknownIdentity:return "reset:identity_unknown";
    case Reason::UnknownLogic:return "reset:native_logic_unknown";
    case Reason::UnknownNative:return "reset:native_unknown";
    case Reason::UnknownStrategy:return "reset:strategy_unknown";
    case Reason::OutsideAdmission:return "reset:outside_hypothesis_lazy_admission";
    case Reason::InvalidClock:return "reset:invalid_clock";
    case Reason::UnknownAtoms:return "reset:atoms_unknown";
    case Reason::NoAtoms:return "reset:no_usable_atoms";
    case Reason::UnknownBudget:return "reset:budget_unknown";
    case Reason::InsufficientBudget:return "reset:insufficient_budget";
    case Reason::CounterRegression:return "reset:clock_or_counter_regression";
    case Reason::Unsafe:return "unsafe_continuity_only";
    case Reason::Warmup:return "end_before_warmup";
    case Reason::MissingWindows:return profile==Profile::Late40?"three_actual_safe_40CPU_40wall_intervals_missing":"three_actual_safe_20CPU_20wall_intervals_missing";
    case Reason::ReferenceConflicts:return profile==Profile::Late40?"reference_conflicts_below8":"reference_conflicts_below32";
    case Reason::NoRateDrop:return "no_sustained_conflict_rate_drop";
    case Reason::NoSecondary:return "no_supported_secondary_stall_signal";
    case Reason::LegacyPriority:return "legacy_priority_blocks_supplement";
    case Reason::Eligible:return "eligible";
    case Reason::UnknownGlobalClaim:return "reset:global_claim_unknown";
    case Reason::AlreadyClaimed:return "already_attempted";
    case Reason::UnknownLegacy:return "reset:legacy_unknown";
    case Reason::CapacityUnknown:return "reset:fixed_ring_capacity_unknown";
  }
  return "unknown";
}
class Gate {
 public:
  static constexpr size_t capacity=4096;
  explicit Gate(Profile profile=Profile::Legacy) noexcept : d_buckets{},d_identity{},d_begin(0),d_count(0),d_stamp(0),d_identity_known(false),d_claimed(false),d_profile(profile) {}
  void invalidate() noexcept {d_begin=0;d_count=0;d_identity_known=false;}
  void resetForNewQuery() noexcept {invalidate();d_claimed=false;}
  size_t retainedSamples() const noexcept {return d_count;}
  Decision observe(const Observation& o) noexcept {
    Decision out{};
    const auto reject=[&](Reason r,bool clear=false,bool unknown=false) noexcept {
      out.reason=r;out.unknown=unknown;if(clear)invalidate();return out;
    };
    if(!o.admission_known)return reject(Reason::UnsupportedSample,true,true);
    if(!o.evaluated||!o.admitted)return reject(Reason::NotAdmitted);
    if(!o.global_claim_known)return reject(Reason::UnknownGlobalClaim,true,true);
    if(o.globally_claimed)d_claimed=true;
    if(d_claimed)return reject(Reason::AlreadyClaimed,true);
    if(!o.original_lra||!o.schema_supported)return reject(Reason::UnsupportedSample,true,true);
    const auto& id=o.identity;
    if(!o.identity_bound||!id.pid||!id.context||!id.epoch||!id.generation||id.frontend!=Frontend::MiniSatSmt)
      return reject(Reason::UnknownIdentity,true,true);
    if(id.native_logic!=Logic::QfLra&&id.native_logic!=Logic::QfLira)return reject(Reason::UnknownLogic,true,true);
    constexpr uint32_t signals=Known::Wall|Known::CPU|Known::Conflicts|Known::Decisions|Known::Safe;
    if(!o.native_available||(o.known&signals)!=signals)return reject(Reason::UnknownNative,true,true);
    if(id.strategy<0)return reject(Reason::UnknownStrategy,true,true);
    if(!std::isfinite(o.elapsed_s)||o.elapsed_s<0)return reject(Reason::InvalidClock,true,true);
    if(o.elapsed_s<58)return reject(Reason::OutsideAdmission,true);
    if(!(o.known&Known::Atoms))return reject(Reason::UnknownAtoms,true,true);
    if(!o.atoms)return reject(Reason::NoAtoms,true);
    bool budget=std::isfinite(o.global_remaining_s)&&o.global_remaining_s>=0
      &&std::isfinite(o.effective_remaining_s)&&o.effective_remaining_s>=0;
    double expected=0;
    if(id.stage==Stage::Finite) {
      budget=budget&&o.stage_remaining_present&&std::isfinite(o.stage_remaining_s)&&o.stage_remaining_s>=0;
      expected=o.global_remaining_s<o.stage_remaining_s?o.global_remaining_s:o.stage_remaining_s;
    } else if(id.stage==Stage::Unbounded) {
      budget=budget&&!o.stage_remaining_present;expected=o.global_remaining_s;
    } else budget=false;
    if(!budget||std::fabs(o.effective_remaining_s-expected)>.01)return reject(Reason::UnknownBudget,true,true);
    if(o.effective_remaining_s<90)return reject(Reason::InsufficientBudget,true);
    if(!o.legacy_known)return reject(Reason::UnknownLegacy,true,true);
    if(!d_identity_known||!same(d_identity,id)) {invalidate();d_identity=id;d_identity_known=true;}
    if(d_count) {
      const auto& p=point(d_count-1);
      if(o.wall_ns<=p.e.wall_ns||o.cpu_ns<p.e.cpu_ns||o.conflicts<p.e.conflicts||o.decisions<p.e.decisions
          ||((o.known&Known::Propagation)&&p.propagation_known&&o.propagations<p.propagations))
        return reject(Reason::CounterRegression,true);
    }
    if(d_count==capacity)return reject(Reason::CapacityUnknown,true,true);
    point(d_count++)={{o.wall_ns,o.cpu_ns,o.conflicts,o.decisions,o.atoms,o.source_line,o.elapsed_s,o.effective_remaining_s,o.safe},
      o.propagations,o.trail_hash,o.trail_size,bool(o.known&Known::Propagation),bool(o.known&Known::Trail)};
    if(!o.safe)return reject(Reason::Unsafe);
    if(o.elapsed_s<120)return reject(Reason::Warmup);
    out.mature=true;
    const auto profile=parameters(d_profile);
    std::array<size_t,4> edge{};edge[3]=d_count-1;
    for(int w=2;w>=0;--w) {
      bool found=false;const auto& end=point(edge[w+1]).e;
      for(size_t i=edge[w+1];i>0;) {
        --i;const auto& p=point(i).e;
        if(p.safe&&end.wall_ns-p.wall_ns>=profile.window_ns&&end.cpu_ns-p.cpu_ns>=profile.window_ns) {edge[w]=i;found=true;break;}
      }
      if(!found)return reject(Reason::MissingWindows);
    }
    for(size_t w=0;w<3;++w) {
      auto& dst=out.windows[w];const auto& a=point(edge[w]).e;const auto& b=point(edge[w+1]).e;
      dst.from=a;dst.to=b;
      dst.cpu_s=double(b.cpu_ns-a.cpu_ns)/1e9;dst.wall_s=double(b.wall_ns-a.wall_ns)/1e9;
      dst.conflicts=b.conflicts-a.conflicts;dst.decisions=b.decisions-a.decisions;
      dst.conflict_rate=double(dst.conflicts)/dst.cpu_s;dst.decision_rate=double(dst.decisions)/dst.cpu_s;
      bool missing=false;uint32_t most=0;nextStamp();
      for(size_t i=edge[w]+1;i<=edge[w+1];++i) {
        const auto& p=point(i);const double gap=double(p.e.wall_ns-point(i-1).e.wall_ns)/1e9;
        if(gap>dst.max_logged_gap_s)dst.max_logged_gap_s=gap;
        if(!p.trail_known){missing=true;continue;}
        if(!p.trail_size)continue;
        ++dst.trail_samples;const uint32_t n=increment(p.trail_hash);if(n>most)most=n;
      }
      dst.repeat_known=!missing&&dst.trail_samples>=8;
      if(dst.repeat_known)dst.repeat_fraction=double(most)/dst.trail_samples;
    }
    out.windows_available=true;
    // The oldest needed safe endpoint cannot move backwards as cumulative
    // CPU/wall advance. Retain it and all following observations in the ring.
    if(edge[0]) {d_begin=(d_begin+edge[0])%capacity;d_count-=edge[0];}
    const auto& ref=out.windows[0];
    if(ref.conflicts<profile.reference_conflicts)return reject(Reason::ReferenceConflicts);
    for(size_t w=0;w<2;++w) {
      out.conflict_ratios[w]=out.windows[w+1].conflict_rate/ref.conflict_rate;
      if(out.conflict_ratios[w]>profile.rate_ratio)return reject(Reason::NoRateDrop);
    }
    out.primary=true;
    for(size_t w=0;w<2;++w) {
      const auto& r=out.windows[w+1];
      out.decision_ratio_known[w]=ref.decision_rate>0;
      if(out.decision_ratio_known[w])out.decision_ratios[w]=r.decision_rate/ref.decision_rate;
      out.secondary[w]=(out.decision_ratio_known[w]&&out.decision_ratios[w]<=profile.rate_ratio)||(r.repeat_known&&r.repeat_fraction>=.8);
    }
    if(!out.secondary[0]||!out.secondary[1])return reject(Reason::NoSecondary);
    if(o.legacy_eligible)return reject(Reason::LegacyPriority);
    out.eligible=true;out.reason=Reason::Eligible;return out;
  }
 private:
  struct Point {Endpoint e;uint64_t propagations,trail_hash,trail_size;bool propagation_known,trail_known;};
  struct Bucket {uint64_t key,stamp;uint32_t count;};
  static constexpr size_t tableSize=8192;
  std::array<Point,capacity> d_points;
  std::array<Bucket,tableSize> d_buckets;
  Identity d_identity;
  size_t d_begin,d_count;
  uint64_t d_stamp;
  bool d_identity_known,d_claimed;
  Profile d_profile;
  Point& point(size_t n) noexcept {return d_points[(d_begin+n)%capacity];}
  const Point& point(size_t n) const noexcept {return d_points[(d_begin+n)%capacity];}
  void nextStamp() noexcept {
    if(++d_stamp==0){for(auto& b:d_buckets)b.stamp=0;d_stamp=1;}
  }
  uint32_t increment(uint64_t key) noexcept {
    size_t index=size_t((key^(key>>33))*0xff51afd7ed558ccdULL)&(tableSize-1);
    for(size_t n=0;n<tableSize;++n,index=(index+1)&(tableSize-1)) {
      auto& b=d_buckets[index];
      if(b.stamp!=d_stamp){b={key,d_stamp,1};return 1;}
      if(b.key==key)return ++b.count;
    }
    return 0; // At most4096 keys enter an8192 table; unreachable under ring bound.
  }
};
}  // namespace steersmt::lracoarse
#endif
