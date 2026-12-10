#ifndef STEERSMT_NATIVE_ATTRIBUTION_CLOCK_H
#define STEERSMT_NATIVE_ATTRIBUTION_CLOCK_H

// Experimental diagnostics only. No proof, scheduling, admission or query
// budget decisions depend on these best-effort observations. All strings in
// this interface are fixed literals: no formula, response, reason, key or
// arbitrary environment value can enter a record.
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace steersmt::attribution {

enum class Event : uint8_t {
  HELPER_SPAWN, RESPONSE_OBSERVED, RESPONSE_FAILED, CANDIDATE_ACCEPTED,
  PREFORK, BRANCH_START, BRANCH_RESULT, LEMMA_SENT, LEMMA_IMPORT,
  RECOMMENDATION_LATCHED, HELPER_DUE
};
enum class Backend : uint8_t { Unknown, CaDiCaL, MiniSat, EagerBv };
enum class Side : uint8_t { Unknown, Positive, Negative, Unguided };
enum class Verdict : uint8_t { Unknown, Sat, Unsat, Error };

inline const char* eventName(Event event) noexcept {
  switch (event) {
    case Event::HELPER_SPAWN: return "HELPER_SPAWN";
    case Event::RESPONSE_OBSERVED: return "RESPONSE_OBSERVED";
    case Event::RESPONSE_FAILED: return "RESPONSE_FAILED";
    case Event::CANDIDATE_ACCEPTED: return "CANDIDATE_ACCEPTED";
    case Event::PREFORK: return "PREFORK";
    case Event::BRANCH_START: return "BRANCH_START";
    case Event::BRANCH_RESULT: return "BRANCH_RESULT";
    case Event::LEMMA_SENT: return "LEMMA_SENT";
    case Event::LEMMA_IMPORT: return "LEMMA_IMPORT";
    case Event::RECOMMENDATION_LATCHED: return "RECOMMENDATION_LATCHED";
    case Event::HELPER_DUE: return "HELPER_DUE";
  }
  return nullptr;
}
inline const char* backendName(Backend backend) noexcept {
  switch (backend) {
    case Backend::Unknown: return "unknown";
    case Backend::CaDiCaL: return "cadical_cdclt";
    case Backend::MiniSat: return "minisat_cdclt";
    case Backend::EagerBv: return "eager_bv";
  }
  return nullptr;
}
inline const char* sideName(Side side) noexcept {
  switch (side) {
    case Side::Unknown: return nullptr;
    case Side::Positive: return "positive";
    case Side::Negative: return "negative";
    case Side::Unguided: return "unguided";
  }
  return nullptr;
}
inline const char* verdictName(Verdict verdict) noexcept {
  switch (verdict) {
    case Verdict::Unknown: return nullptr;
    case Verdict::Sat: return "sat";
    case Verdict::Unsat: return "unsat";
    case Verdict::Error: return "error";
  }
  return nullptr;
}

struct PreserveErrno {
  int saved = errno;
  ~PreserveErrno() { errno = saved; }
};

inline bool enabled() noexcept {
  static const bool value = [] {
    const char* p = std::getenv("CVC5_STEER_NATIVE_ATTRIBUTION");
    return p && p[0] == '1' && p[1] == 0;
  }();
  return value;
}

inline uint64_t monotonicNs() noexcept {
  PreserveErrno preserve;
  timespec now{};
  if (::clock_gettime(CLOCK_MONOTONIC, &now) || now.tv_sec < 0
      || now.tv_nsec < 0 || now.tv_nsec >= 1000000000L
      || uint64_t(now.tv_sec) > (std::numeric_limits<uint64_t>::max()-uint64_t(now.tv_nsec))/1000000000ULL)
    return 0;
  return uint64_t(now.tv_sec)*1000000000ULL+uint64_t(now.tv_nsec);
}

// This is metadata only; the existing numeric model/clock validation remains
// authoritative. The immutable launcher t0 is never replaced by an old gate t.
inline uint64_t queryStartNs() noexcept {
  PreserveErrno preserve;
  if (!enabled()) return 0;
  static const uint64_t start = [] {
    const char* p = std::getenv("STEERSMT_RUN_START_NS");
    if (!p || !*p || *p == '0') return uint64_t(0);
    uint64_t n=0;
    unsigned count=0;
    for (; *p; ++p) {
      if (++count>20 || *p<'0' || *p>'9'
          || n>(std::numeric_limits<uint64_t>::max()-unsigned(*p-'0'))/10)
        return uint64_t(0);
      n=n*10+unsigned(*p-'0');
    }
    return n;
  }();
  return start;
}

class Buffer {
 public:
  static constexpr size_t Capacity=1024;
  void literal(const char* p) noexcept {
    for (; *p; ++p) { if (size==Capacity) { valid=false; return; } bytes[size++]=*p; }
  }
  void number(uint64_t n) noexcept {
    char reverse[20]; size_t count=0;
    do { reverse[count++]=char('0'+n%10);n/=10; } while(n);
    while(count) { if(size==Capacity){valid=false;return;}bytes[size++]=reverse[--count]; }
  }
  void signedNumber(int64_t n) noexcept {
    if(n<0){literal("-");number(uint64_t(-(n+1))+1);}else number(uint64_t(n));
  }
  void optionalString(const char* p) noexcept {
    if(!p){literal("null");return;}literal("\"");literal(p);literal("\"");
  }
  void optionalPid(pid_t pid) noexcept {
    if(pid>0)number(uint64_t(pid));else literal("null");
  }
  char bytes[Capacity]{};
  size_t size=0;
  bool valid=true;
};

struct Context {
  Backend backend=Backend::Unknown;
  uint64_t start=0;
  pid_t owner=-1;
  pid_t helper=-1;
  int fd=-1;
};
inline Context& context() noexcept { static thread_local Context value;return value; }
inline Backend backendFromName(const char* name) noexcept {
  if(!name)return Backend::Unknown;
  const auto same=[&](const char* fixed) noexcept {
    const char* p=name;while(*fixed && *p==*fixed){++p;++fixed;}return !*p&&!*fixed;
  };
  if(same("cadical_cdclt"))return Backend::CaDiCaL;
  if(same("minisat_cdclt"))return Backend::MiniSat;
  if(same("eager_bv"))return Backend::EagerBv;
  return Backend::Unknown;
}
inline void bind(Backend backend,uint64_t start,pid_t owner,pid_t helper,int fd) noexcept {
  PreserveErrno preserve;
  if(enabled()) {
    auto& c=context();
    // Repeated numeric samples must not erase a PREFORK coordinator/helper
    // identity inherited by an unguided receiver. Explicit emit() calls still
    // bind their actual event owner and known helper without this fallback.
    if(c.start!=start || c.backend!=backend || c.owner<1)
      c={backend,start,owner,helper,fd};
  }
}
inline std::atomic<uint64_t>& sequence() noexcept {
  static std::atomic<uint64_t> value{0};return value;
}
static_assert(std::atomic<uint64_t>::is_always_lock_free,"diagnostic sequence must be lock free");

// One write, at most1024 bytes, no waits/retries. A regular diagnostic file is
// required: a closed pipe must never SIGPIPE a solver. The normal private
// NativeSupervisor stderr capture and the original duplicated telemetry FD are
// regular files. Missing/failed writes remain unobserved, never zero events.
inline bool emit(Event event, Backend backend, uint64_t query_start_ns,
                 pid_t owner_pid, pid_t helper_pid=-1, int candidate=-1,
                 Side side=Side::Unknown, pid_t branch_pid=-1,
                 Verdict verdict=Verdict::Unknown, int wait_status=-1,
                 int fd=STDERR_FILENO, uint64_t scope=0, int clause_count=-1,
                 uint64_t recommendation_basis_ns=0,
                 uint64_t grace_ns=std::numeric_limits<uint64_t>::max()) noexcept {
  PreserveErrno preserve;
  if (!enabled()) return false;
  const auto name=eventName(event);
  const auto backendText=backendName(backend);
  if(!name || !backendText || unsigned(side)>unsigned(Side::Unguided)
      || unsigned(verdict)>unsigned(Verdict::Error) || candidate < -2 || candidate > 2
      || clause_count < -1 || clause_count > 12 || wait_status < -1 || fd<0)
    return false;
  const auto stamp=monotonicNs();
  if(!query_start_ns || !stamp || stamp<query_start_ns)return false;
  context()={backend,query_start_ns,owner_pid,helper_pid,fd};
  struct stat file{};
  if(::fstat(fd,&file) || !S_ISREG(file.st_mode))return false;
  const auto seq=sequence().fetch_add(1,std::memory_order_relaxed);
  if(seq==std::numeric_limits<uint64_t>::max())return false;
  Buffer out;
  out.literal("[steersmt-native-attribution] {\"schema_version\":\"native_attribution_clock_v1\",\"clock\":\"CLOCK_MONOTONIC\",\"event\":\"");
  out.literal(name);out.literal("\",\"backend\":\"");out.literal(backendText);
  out.literal("\",\"monotonic_ns\":");out.number(stamp);
  out.literal(",\"query_start_ns\":");out.number(query_start_ns);
  out.literal(",\"elapsed_ns\":");out.number(stamp-query_start_ns);
  out.literal(",\"pid\":");out.number(uint64_t(::getpid()));
  out.literal(",\"owner_pid\":");out.optionalPid(owner_pid);
  out.literal(",\"helper_pid\":");out.optionalPid(helper_pid);
  out.literal(",\"candidate_index\":");
  if(candidate==-1 && side==Side::Unknown)out.literal("null");else out.signedNumber(candidate);
  out.literal(",\"side\":");out.optionalString(sideName(side));
  out.literal(",\"branch_pid\":");out.optionalPid(branch_pid);
  out.literal(",\"verdict\":");out.optionalString(verdictName(verdict));
  out.literal(",\"wait_status\":");
  if(wait_status<0)out.literal("null");else out.signedNumber(wait_status);
  out.literal(",\"scope\":");if(scope)out.number(scope);else out.literal("null");
  out.literal(",\"clause_count\":");if(clause_count<0)out.literal("null");else out.number(uint64_t(clause_count));
  out.literal(",\"sequence\":");out.number(seq);
  out.literal(",\"recommendation_basis_ns\":");
  if(recommendation_basis_ns)out.number(recommendation_basis_ns);else out.literal("null");
  out.literal(",\"grace_ns\":");
  if(grace_ns==std::numeric_limits<uint64_t>::max())out.literal("null");else out.number(grace_ns);
  out.literal("}\n");
  return out.valid && ::write(fd,out.bytes,out.size)==ssize_t(out.size);
}

// Diagnostic context was established by the actual backend event before fork
// and is inherited by the unguided branch. It conveys no proof authority.
inline bool emitCurrent(Event event, int candidate, Side refuted_side,
                        uint64_t scope, int clause_count=-1) noexcept {
  PreserveErrno preserve;
  if(!enabled())return false;
  const auto c=context();
  return emit(event,c.backend,c.start,c.owner,c.helper,candidate,refuted_side,
              -1,Verdict::Unsat,-1,c.fd,scope,clause_count);
}
} // namespace steersmt::attribution
#endif
