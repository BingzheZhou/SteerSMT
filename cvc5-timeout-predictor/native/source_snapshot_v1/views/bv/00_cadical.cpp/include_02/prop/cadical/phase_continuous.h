#ifndef STEERSMT_EAGER_PHASE_CONTINUOUS_H
#define STEERSMT_EAGER_PHASE_CONTINUOUS_H

#include "prop/cadical/paper_gate_observer.h"
#include "prop/cadical/phase_coverage_sender.h"
#include "prop/cadical/phase_coverage_monitor.h"

namespace cvc5::internal::prop::paper_gate {

struct PhaseContinuousEvidence
{
  Evidence counts;
  uint64_t generation = 0;
  uint64_t last_pause_begin_ns = 0;
  uint64_t last_pause_end_ns = 0;
};

class PhaseContinuous
{
 public:
  void structureBoundary() noexcept
  {
    d_recording = d_cdcl = false;
    ++d_generation;
    d_pauseBegin = d_pauseEnd = 0;
  }

  void enter(uint64_t now, unsigned level) noexcept
  {
    if (!d_recording)
    {
      d_monitor.reset(now);
      if (d_generation == 0) ++d_generation;
      d_recording = true;
      recordLevel(now, level);
    }
    else
    {
      if (level != d_level) { structureBoundary(); return; }
      d_pauseEnd = now;
      recordLevel(now, level);
    }
    d_cdcl = true;
  }

  void leave(uint64_t now, unsigned level) noexcept
  {
    if (!d_recording || !d_cdcl) return;
    if (level != d_level) { structureBoundary(); return; }
    recordLevel(now, level);
    d_cdcl = false;
    d_pauseBegin = now;
    d_pauseEnd = 0;
  }

  void recordLevel(uint64_t now, unsigned level) noexcept
  {
    if (!d_recording) return;
    d_monitor.onDecisionLevel(now, level);
    d_level = level;
  }

  void conflict(uint64_t now) noexcept
  {
    if (d_recording) d_monitor.onConflict(now);
  }

  void restart(uint64_t now) noexcept
  {
    if (d_recording) d_monitor.onRestart(now);
  }

  uint64_t generation() const noexcept { return d_generation; }

  PhaseContinuousEvidence safePoint(uint64_t now, unsigned level, bool* knownSkip = nullptr) noexcept
  {
    if (knownSkip) *knownSkip = false;
    if (!d_recording || !d_cdcl) { if (knownSkip) *knownSkip = true; return {}; }
    if (level != d_level) { structureBoundary(); return {}; }
    return {d_monitor.evaluate(now, level, knownSkip), d_generation, d_pauseBegin, d_pauseEnd};
  }

 private:
  CoverageMonitor d_monitor;
  uint64_t d_generation = 0;
  uint64_t d_pauseBegin = 0;
  uint64_t d_pauseEnd = 0;
  unsigned d_level = 0;
  bool d_recording = false;
  bool d_cdcl = false;
};

inline bool eagerPhaseContinuousEnabled() noexcept
{
  const int saved = errno;
  static const bool enabled = [] {
    const char* flag = std::getenv("CVC5_STEER_EAGER_PHASE_CONTINUOUS");
    return flag && std::strcmp(flag, "1") == 0;
  }();
  errno = saved;
  return enabled;
}

inline void emitPhaseContinuous(const void* worker, const PhaseContinuousEvidence& v, PhaseCoverage* coverage = nullptr) noexcept
{
  const Evidence& e = v.counts;
  const int fd = observerFd();
  if (fd < 0 || !e.fresh || !e.ready) return;
  const uint64_t seq = coverage ? coverage->attempt() : 0;
  char line[768];
  int n = std::snprintf(line, sizeof(line),
      "{\"v\":1,\"frontend\":\"eager_bv_phase_continuous\",\"pid\":%ld,\"context\":%" PRIuPTR
      ",\"origin_ns\":%" PRIu64 ",\"end_ns\":%" PRIu64 ",\"observed_ns\":%" PRIu64
      ",\"conflicts_total\":%" PRIu64 ",\"reference_conflicts\":%" PRIu64
      ",\"recent_conflicts\":%" PRIu64 ",\"restarts_total\":%" PRIu64
      ",\"recent_max_level\":%u,\"current_level\":%u,\"eligible\":%s"
      ",\"structure_generation\":%" PRIu64 ",\"last_pause_begin_ns\":%" PRIu64
      ",\"last_pause_end_ns\":%" PRIu64 "}",
      static_cast<long>(getpid()), reinterpret_cast<uintptr_t>(worker),
      e.origin_ns, e.end_ns, e.observed_ns, e.conflicts_total, e.reference_conflicts,
      e.recent_conflicts, e.restarts_total, e.recent_max_level, e.current_level,
      e.eligible ? "true" : "false", v.generation, v.last_pause_begin_ns,
      v.last_pause_end_ns);
  if (coverage && n > 0 && static_cast<size_t>(n) < sizeof(line))
  {
    const int suffix = std::snprintf(line + n - 1, sizeof(line) - (n - 1),
        ",\"coverage_stream\":%" PRIu64 ",\"coverage_seq\":%" PRIu64 "}", coverage->serial(), seq);
    n = suffix > 0 ? n - 1 + suffix : -1;
  }
  if (n > 0 && static_cast<size_t>(n) < sizeof(line))
  {
    ssize_t sent = send(fd, line, static_cast<size_t>(n), MSG_DONTWAIT | MSG_NOSIGNAL);
    if (coverage) coverage->sent(sent, static_cast<size_t>(n));
  }
  else if (coverage) coverage->formatFailure();
}

}  // namespace cvc5::internal::prop::paper_gate

#endif
