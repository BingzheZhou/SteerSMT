#ifndef STEERSMT_EAGER_PHASE_COVERAGE_FIXTURE_H
#define STEERSMT_EAGER_PHASE_COVERAGE_FIXTURE_H

#include "prop/cadical/paper_gate_observer.h"

#include <atomic>
#include <limits>
#include <sys/syscall.h>

namespace cvc5::internal::prop::paper_gate {

struct PhaseCoverageConfig
{
  int fd = -1;
  uint64_t queryStart = 0;
};

inline PhaseCoverageConfig phaseCoverageConfig() noexcept
{
  const char* flag = std::getenv("CVC5_STEER_EAGER_PHASE_COVERAGE");
  const char* descriptor = std::getenv("CVC5_STEER_EAGER_PHASE_COVERAGE_FD");
  const char* clock = std::getenv("CVC5_STEER_EAGER_PHASE_COVERAGE_QUERY_START_NS");
  if (!flag || std::strcmp(flag, "1") || !descriptor || !*descriptor || !clock || !*clock)
  {
    return {};
  }
  const int saved = errno;
  char* end = nullptr;
  errno = 0;
  const long fd = std::strtol(descriptor, &end, 10);
  bool valid = errno == 0 && observerFd() >= 3 && *end == '\0' && fd >= 3 && fd <= INT_MAX && fd != observerFd();
  errno = 0;
  const uint64_t start = std::strtoull(clock, &end, 10);
  valid = valid && errno == 0 && *end == '\0' && *clock >= '0' && *clock <= '9'
          && start > 0 && start < std::numeric_limits<uint64_t>::max() - 600000000000ULL;
  int kind = 0;
  socklen_t size = sizeof(kind);
  sockaddr_un addr{};
  socklen_t addrSize = sizeof(addr);
  valid = valid && !getsockname(static_cast<int>(fd), reinterpret_cast<sockaddr*>(&addr), &addrSize)
          && addr.sun_family == AF_UNIX && !getsockopt(static_cast<int>(fd), SOL_SOCKET, SO_TYPE, &kind, &size)
          && kind == SOCK_DGRAM;
  errno = saved;
  return valid ? PhaseCoverageConfig{static_cast<int>(fd), start} : PhaseCoverageConfig{};
}

class PhaseCoverage
{
 public:
  void preAttach(const void* worker, uint64_t now, PhaseCoverageConfig cfg) noexcept
  {
    if (cfg.fd < 3 || !cfg.queryStart) return;
    d_fd = cfg.fd;
    d_start = cfg.queryStart;
    d_context = reinterpret_cast<uintptr_t>(worker);
    d_serial = nextSerial().fetch_add(1, std::memory_order_relaxed);
    d_preAttach = now;
    if (now < cfg.queryStart)
    {
      (void)registry("observer_lifecycle_clock_error", 0, now);
      d_fd = -1;
      return;
    }
    if (!registry("observer_pre_attach",0,now)) ++d_controlFailures;
  }

  void postAttach(bool attached, uint64_t now) noexcept
  {
    if (!enabled()) return;
    if (!now || now < d_preAttach)
    {
      (void)registry("observer_lifecycle_clock_error", 0, now);
      d_fd = -1;
      return;
    }
    d_lastEvent = d_begin = now;
    if (!registry(attached ? "observer_attached" : "observer_attach_failed",0,now)) ++d_controlFailures;
    if (!attached) { d_fd = -1; return; }
    d_registryLost = !control("register", 0, now);
  }

  bool enabled() const noexcept { return d_fd >= 0; }
  uint64_t serial() const noexcept { return d_serial; }
  static uint64_t lifetimeHigh() noexcept
  {
    return nextSerial().load(std::memory_order_acquire) - 1;
  }

  // Called before processing a native event. The strict > puts events at the
  // exact boundary in the sealed prefix too. No cutoff is backdated.
  void beforeEvent(uint64_t now) noexcept
  {
    if (!enabled()) return;
    if (!now || now < d_lastEvent)
    {
      ++d_clockFailures;
      return;
    }
    for (unsigned slot = 0; slot < 2; ++slot)
    {
      const unsigned due = slot == 0 ? 240 : 360;
      if (!(d_emittedCheckpoints & (1U << slot)) && d_begin <= d_start + due * 1000000000ULL
          && now > d_start + due * 1000000000ULL)
      {
        d_emittedCheckpoints |= 1U << slot;
        if (!registry("registry_cutoff",due,now)) ++d_controlFailures;
        if (!control("watermark", due, now)) ++d_controlFailures;
      }
    }
    d_lastEvent = now;
  }

  void lifecycle(uint64_t generation, bool restart, uint64_t now) noexcept
  {
    if (!enabled()) return;
    if (restart) ++d_restarts;
    if (generation == d_generation) return;
    if (generation != d_generation + 1) ++d_epochFailures;
    d_generation = generation;
    ++d_boundaries;
    if (!control("generation", 0, now)) ++d_controlFailures;
  }

  void skip(bool verifiedNoOpportunity) noexcept
  {
    if (!enabled()) return;
    ++d_safePoints;
    if (verifiedNoOpportunity) ++d_verifiedSkip;
    else ++d_unknownSkip;
  }

  uint64_t attempt() noexcept
  {
    ++d_safePoints;
    return ++d_attempts;
  }

  void sent(ssize_t written, size_t complete) noexcept
  {
    if (written == static_cast<ssize_t>(complete)) ++d_sent;
    else ++d_dataDrops;
  }

  void formatFailure() noexcept { ++d_formatFailures; }

  void preDetach(uint64_t now) noexcept
  {
    if (!enabled()) return;
    beforeEvent(now);
    d_preDetach = now;
    if (!registry("observer_pre_detach", 0, now)) ++d_controlFailures;
  }

  void postDetach(bool detached, uint64_t now) noexcept
  {
    if (!enabled()) return;
    const bool cleared = detached && d_preDetach && now >= d_preDetach && d_preDetach >= d_lastEvent;
    if (!registry(cleared ? "observer_detached" : "observer_detach_failed",0,now)) ++d_controlFailures;
    // A cutoff crossed during detach has no causal watermark. Closure is only
    // emitted after verified detach and never backfills the transition.
    if (cleared && !control("closed", 0, now)) ++d_controlFailures;
    d_fd = -1;
  }

 private:
  static std::atomic<uint64_t>& nextSerial() noexcept
  {
    static std::atomic<uint64_t> next{1};
    return next;
  }

  bool registry(const char* kind, unsigned due, uint64_t now) const noexcept
  {
    const int saved=errno;
    char text[512];
    const uint64_t top=lifetimeHigh();
    const int n=std::snprintf(text,sizeof(text),
        "{\"v\":1,\"control\":\"bv_direct_registry\",\"event\":\"%s\",\"pid\":%ld,\"tid\":%ld,\"context\":%" PRIuPTR
        ",\"stream\":%" PRIu64 ",\"lifetime_high\":%" PRIu64 ",\"query_start_ns\":%" PRIu64
        ",\"observed_ns\":%" PRIu64 ",\"birth_ns\":%" PRIu64 ",\"cutoff_s\":%u}",kind,
        static_cast<long>(getpid()),static_cast<long>(syscall(SYS_gettid)),d_context,d_serial,top,d_start,now,d_preAttach,due);
    const bool ok=n>0 && static_cast<size_t>(n)<sizeof(text)
        && send(d_fd,text,static_cast<size_t>(n),MSG_DONTWAIT|MSG_NOSIGNAL)==n;
    errno=saved;
    return ok;
  }

  bool control(const char* kind, unsigned due, uint64_t now) const noexcept
  {
    const int saved = errno;
    char buffer[768];
    const int n = std::snprintf(buffer, sizeof(buffer),
        "{\"v\":1,\"control\":\"bv_phase_coverage\",\"event\":\"%s\",\"pid\":%ld,\"context\":%" PRIuPTR
        ",\"stream\":%" PRIu64 ",\"query_start_ns\":%" PRIu64 ",\"watermark_ns\":%" PRIu64
        ",\"birth_ns\":%" PRIu64 ",\"cutoff_s\":%u,\"generation\":%" PRIu64
        ",\"attempt_high\":%" PRIu64 ",\"sent\":%" PRIu64 ",\"data_drops\":%" PRIu64
        ",\"format_failures\":%" PRIu64 ",\"control_failures\":%" PRIu64 ",\"safe_points\":%" PRIu64
        ",\"verified_skips\":%" PRIu64 ",\"unknown_skips\":%" PRIu64 ",\"clock_failures\":%" PRIu64
        ",\"epoch_failures\":%" PRIu64 ",\"boundaries\":%" PRIu64 ",\"restarts\":%" PRIu64
        ",\"registration_lost\":%s}", kind, static_cast<long>(getpid()),
        d_context, d_serial, d_start, now, d_begin, due, d_generation, d_attempts, d_sent, d_dataDrops,
        d_formatFailures, d_controlFailures, d_safePoints, d_verifiedSkip, d_unknownSkip, d_clockFailures,
        d_epochFailures, d_boundaries, d_restarts, d_registryLost ? "true" : "false");
    const bool valid = n > 0 && static_cast<size_t>(n) < sizeof(buffer)
                       && send(d_fd, buffer, static_cast<size_t>(n), MSG_DONTWAIT | MSG_NOSIGNAL) == n;
    errno = saved;
    return valid;
  }

  int d_fd = -1;
  uintptr_t d_context = 0;
  uint64_t d_serial = 0, d_start = 0, d_begin = 0, d_lastEvent = 0, d_generation = 0;
  uint64_t d_preAttach = 0, d_preDetach = 0;
  uint64_t d_attempts = 0, d_sent = 0, d_dataDrops = 0, d_formatFailures = 0, d_controlFailures = 0;
  uint64_t d_safePoints = 0, d_verifiedSkip = 0, d_unknownSkip = 0, d_clockFailures = 0, d_epochFailures = 0;
  uint64_t d_boundaries = 0, d_restarts = 0;
  uint32_t d_emittedCheckpoints = 0;
  bool d_registryLost = false;
};

}  // namespace cvc5::internal::prop::paper_gate

#endif
