#ifndef STEERSMT_EXPERIMENTAL_SPARSE_NIA_CANDIDATE_H
#define STEERSMT_EXPERIMENTAL_SPARSE_NIA_CANDIDATE_H
// PURE OFFLINE CANDIDATE. No host integration, request ownership, or API action.
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
namespace steersmt::sparse_nia {
enum class Frontend : uint8_t { Unknown, MiniSatSmt, CaDiCaLSmt, EagerBv };
enum class Logic : uint8_t { Unknown, QfNia, QfUfNia, Other };
enum class StageKind : uint8_t { Unknown, Finite, Unbounded };
struct Identity {
  uint64_t pid=0,context=0,epoch=0;
  std::optional<uint64_t> generation;
  Frontend frontend=Frontend::Unknown;
  int64_t strategy_id=-1;
  StageKind stage_kind=StageKind::Unknown;
};
inline bool equalIdentity(const Identity& a,const Identity& b) noexcept {
  return a.pid==b.pid&&a.context==b.context&&a.epoch==b.epoch
      &&a.generation==b.generation&&a.frontend==b.frontend
      &&a.strategy_id==b.strategy_id&&a.stage_kind==b.stage_kind;
}
struct Config {
  double warmup_s=300.0;
  uint64_t min_cpu_ns=10000000000ULL,min_wall_ns=10000000000ULL;
  uint64_t max_gap_wall_ns=2000000000ULL;
  uint64_t max_conflict_delta=4,min_decision_delta=10000;
  double min_cpu_wall_fraction=0.5,min_remaining_s=90.0;
};
struct Observation {
  Identity identity;
  Logic original_logic=Logic::Unknown,native_logic=Logic::Unknown;
  std::optional<uint64_t> wall_ns,cpu_ns,conflicts,decisions;
  double query_elapsed_s=0,global_remaining_s=0,effective_remaining_s=0;
  std::optional<double> stage_remaining_s;
  uint64_t usable_atoms=0,sequence=0;
  bool admitted=false,native_active=false,safe=false,global_claimed=false;
};
enum class Reason : uint8_t {
  Eligible,InvalidConfig,Claimed,OutsideScope,UnknownIdentity,Inactive,
  NotAdmitted,Unsafe,NoAtoms,MissingClock,MissingCounters,InvalidBudget,
  InsufficientBudget,InvalidQueryClock,QueryClockDecreased,IdentityChanged,
  FirstSample,NonmonotonicWall,CounterDecreased,SampleGap,CapacityExceeded,
  HistoryWarmup,QueryWarmup,CpuNotBusy,ConflictsNotLow,DecisionsNotHigh
};
inline const char* reasonName(Reason r) noexcept {
  switch(r) {
#define CASE(x) case Reason::x:return #x
    CASE(Eligible);CASE(InvalidConfig);CASE(Claimed);CASE(OutsideScope);
    CASE(UnknownIdentity);CASE(Inactive);CASE(NotAdmitted);CASE(Unsafe);
    CASE(NoAtoms);CASE(MissingClock);CASE(MissingCounters);CASE(InvalidBudget);
    CASE(InsufficientBudget);CASE(InvalidQueryClock);CASE(QueryClockDecreased);
    CASE(IdentityChanged);CASE(FirstSample);CASE(NonmonotonicWall);
    CASE(CounterDecreased);CASE(SampleGap);CASE(CapacityExceeded);
    CASE(HistoryWarmup);CASE(QueryWarmup);CASE(CpuNotBusy);
    CASE(ConflictsNotLow);CASE(DecisionsNotHigh);
#undef CASE
  }
  return "UnknownReason";
}
struct Point { uint64_t wall_ns=0,cpu_ns=0,conflicts=0,decisions=0,sequence=0;bool safe=false; };
struct Interval {
  Point from,to;
  uint64_t cpu_ns=0,wall_ns=0,conflict_delta=0,decision_delta=0;
  double cpu_wall_fraction=0;
};
struct Decision {
  bool eligible=false,intervals_available=false;
  Reason reason=Reason::HistoryWarmup;
  std::array<Interval,2> intervals{};
};
class Candidate {
 public:
  static constexpr size_t capacity=1024;
  explicit Candidate(Config c=Config{}) noexcept:d_config(c),d_valid(validConfig(c)){}
  void resetForNewQuery() noexcept {
    d_begin=d_count=0;d_has_identity=false;d_claim_seen=false;d_has_elapsed=false;
  }
  size_t sampleCount() const noexcept{return d_count;}
  const Config& config() const noexcept{return d_config;}
  static bool validConfig(const Config& c) noexcept {
    return std::isfinite(c.warmup_s)&&c.warmup_s>=200&&c.warmup_s<=400
      &&c.min_cpu_ns>=10000000000ULL&&c.min_cpu_ns<=30000000000ULL
      &&c.min_wall_ns>=10000000000ULL&&c.min_wall_ns<=30000000000ULL
      &&c.max_gap_wall_ns>0&&c.max_gap_wall_ns<=2000000000ULL
      &&c.max_conflict_delta<=16&&c.min_decision_delta>=1000
      &&c.min_decision_delta<=1000000&&std::isfinite(c.min_cpu_wall_fraction)
      &&c.min_cpu_wall_fraction>=0.5&&c.min_cpu_wall_fraction<=1.0
      &&std::isfinite(c.min_remaining_s)&&c.min_remaining_s>=90&&c.min_remaining_s<=300;
  }
  Decision observe(const Observation& o) noexcept {
    Decision out;
    auto reject=[&](Reason r,bool reset=true) noexcept {
      if(reset){clearHistory();}out.reason=r;return out;
    };
    if(!d_valid)return reject(Reason::InvalidConfig);
    if(o.global_claimed||d_claim_seen){d_claim_seen=true;return reject(Reason::Claimed);}
    if(o.original_logic!=Logic::QfNia
       ||(o.native_logic!=Logic::QfNia&&o.native_logic!=Logic::QfUfNia)
       ||(o.identity.frontend!=Frontend::MiniSatSmt&&o.identity.frontend!=Frontend::CaDiCaLSmt))return reject(Reason::OutsideScope);
    const auto& id=o.identity;
    if(!id.pid||!id.context||!id.epoch||!id.generation||id.strategy_id<0
       ||(id.stage_kind!=StageKind::Finite&&id.stage_kind!=StageKind::Unbounded))return reject(Reason::UnknownIdentity);
    if(!o.native_active)return reject(Reason::Inactive);
    if(!o.admitted)return reject(Reason::NotAdmitted);
    if(!o.usable_atoms)return reject(Reason::NoAtoms);
    if(!o.wall_ns||!o.cpu_ns)return reject(Reason::MissingClock);
    if(!o.conflicts||!o.decisions)return reject(Reason::MissingCounters);
    if(!std::isfinite(o.query_elapsed_s)||o.query_elapsed_s<0)return reject(Reason::InvalidQueryClock);
    if(!std::isfinite(o.global_remaining_s)||!std::isfinite(o.effective_remaining_s)
       ||o.global_remaining_s<0||o.effective_remaining_s<0
       ||o.effective_remaining_s>o.global_remaining_s+1e-6)return reject(Reason::InvalidBudget);
    if(id.stage_kind==StageKind::Finite) {
      if(!o.stage_remaining_s||!std::isfinite(*o.stage_remaining_s)
         ||*o.stage_remaining_s<0||o.effective_remaining_s>*o.stage_remaining_s+1e-6)return reject(Reason::InvalidBudget);
    } else if(o.stage_remaining_s)return reject(Reason::InvalidBudget);
    if(o.global_remaining_s<d_config.min_remaining_s||o.effective_remaining_s<d_config.min_remaining_s
       ||(o.stage_remaining_s&&*o.stage_remaining_s<d_config.min_remaining_s))return reject(Reason::InsufficientBudget);
    const Point current{*o.wall_ns,*o.cpu_ns,*o.conflicts,*o.decisions,o.sequence,o.safe};
    if(d_has_identity&&!equalIdentity(id,d_identity)) {
      clearHistory();d_identity=id;d_has_identity=true;if(o.safe){append(current);}
      d_last_elapsed=o.query_elapsed_s;d_has_elapsed=true;out.reason=Reason::IdentityChanged;return out;
    }
    if(!d_has_identity){d_identity=id;d_has_identity=true;}
    if(d_has_elapsed&&o.query_elapsed_s<d_last_elapsed)return reject(Reason::QueryClockDecreased);
    d_last_elapsed=o.query_elapsed_s;d_has_elapsed=true;
    if(!d_count){append(current);out.reason=o.safe?Reason::FirstSample:Reason::Unsafe;return out;}
    const auto previous=at(d_count-1);
    if(current.wall_ns<=previous.wall_ns)return reject(Reason::NonmonotonicWall);
    if(current.cpu_ns<previous.cpu_ns||current.conflicts<previous.conflicts||current.decisions<previous.decisions) {
      clearHistory();if(o.safe){append(current);}d_last_elapsed=o.query_elapsed_s;d_has_elapsed=true;out.reason=Reason::CounterDecreased;return out;
    }
    if(current.wall_ns-previous.wall_ns>d_config.max_gap_wall_ns) {
      clearHistory();if(o.safe){append(current);}d_last_elapsed=o.query_elapsed_s;d_has_elapsed=true;out.reason=Reason::SampleGap;return out;
    }
    // Retain the exact most-recent SAFE pair, plus every later valid sample.
    // Unsafe observations check continuity but can never serve as anchors.
    // No implicit wall-horizon truncation: long safe-anchor separation is
    // allowed until the explicit fixed-capacity fail-closed boundary.
    pruneBeforeLatestSafePair();
    if(d_count==capacity){clearHistory();if(o.safe){append(current);}d_last_elapsed=o.query_elapsed_s;d_has_elapsed=true;out.reason=Reason::CapacityExceeded;return out;}
    append(current);
    const size_t end=d_count-1;
    if(!o.safe) {
      // Counter jumps and a new overflowing current interval invalidate stale
      // qualifying history even though this point itself cannot dispatch.
      const auto start=anchor(end);
      if(current.conflicts-previous.conflicts>d_config.max_conflict_delta
         ||(start&&current.conflicts-at(*start).conflicts>d_config.max_conflict_delta))return reject(Reason::ConflictsNotLow);
      return reject(Reason::Unsafe,false);
    }
    const auto mid=anchor(end);
    if(!mid)return reject(Reason::HistoryWarmup,false);
    const auto start=anchor(*mid);if(!start)return reject(Reason::HistoryWarmup,false);
    out.intervals={interval(at(*start),at(*mid)),interval(at(*mid),at(end))};out.intervals_available=true;
    // Recompute BOTH rolling intervals at every endpoint. No eligible flag or
    // old pair is retained across a busy/rejected new interval.
    for(const auto& w:out.intervals) {
      if(w.cpu_wall_fraction<d_config.min_cpu_wall_fraction)return reject(Reason::CpuNotBusy,false);
      if(w.conflict_delta>d_config.max_conflict_delta)return reject(Reason::ConflictsNotLow,false);
      if(w.decision_delta<d_config.min_decision_delta)return reject(Reason::DecisionsNotHigh,false);
    }
    if(o.query_elapsed_s<d_config.warmup_s)return reject(Reason::QueryWarmup,false);
    out.eligible=true;out.reason=Reason::Eligible;return out;
  }
 private:
  const Point& at(size_t i) const noexcept{return d_points[(d_begin+i)%capacity];}
  void append(Point p) noexcept{d_points[(d_begin+d_count)%capacity]=p;++d_count;}
  void clearHistory() noexcept{d_begin=d_count=0;d_has_elapsed=false;}
  std::optional<size_t> anchor(size_t end) const noexcept {
    if(!end)return std::nullopt;
    const auto& b=at(end);
    for(size_t i=end;i-->0;) {
      const auto& a=at(i);
      if(a.safe&&b.wall_ns-a.wall_ns>=d_config.min_wall_ns&&b.cpu_ns-a.cpu_ns>=d_config.min_cpu_ns)return i;
    }
    return std::nullopt;
  }
  void pruneBeforeLatestSafePair() noexcept {
    if(d_count<3)return;
    std::optional<size_t> end;
    for(size_t i=d_count;i-->0;)if(at(i).safe){end=i;break;}
    if(!end)return;
    const auto mid=anchor(*end);if(!mid)return;
    const auto start=anchor(*mid);if(!start||!*start)return;
    d_begin=(d_begin+*start)%capacity;d_count-=*start;
  }
  static Interval interval(const Point& a,const Point& b) noexcept {
    Interval x;x.from=a;x.to=b;x.cpu_ns=b.cpu_ns-a.cpu_ns;x.wall_ns=b.wall_ns-a.wall_ns;
    x.conflict_delta=b.conflicts-a.conflicts;x.decision_delta=b.decisions-a.decisions;
    x.cpu_wall_fraction=double(x.cpu_ns)/double(x.wall_ns);return x;
  }
  Config d_config;bool d_valid;
  Identity d_identity{};bool d_has_identity=false,d_claim_seen=false,d_has_elapsed=false;
  double d_last_elapsed=0;std::array<Point,capacity> d_points{};size_t d_begin=0,d_count=0;
};
} // namespace steersmt::sparse_nia
#endif
