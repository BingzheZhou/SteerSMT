// API0 mechanism diagnostic only; no solver-control or frontend-state changes.
#ifndef CVC5__PROP__MINISAT__PHASE_DIAGNOSTIC_H
#define CVC5__PROP__MINISAT__PHASE_DIAGNOSTIC_H

#include "prop/cadical/bounded_stage_telemetry.h"
#include "prop/cadical/steer_async_api.h"

#include <cstdlib>
#include <cstring>
#include <time.h>

namespace cvc5::internal::Minisat::phasediagnostic {

namespace stage = ::cvc5::internal::prop::steer::boundedstage;
namespace api = ::cvc5::internal::prop::steer;

inline bool enabled() noexcept
{
  static const bool active = []() noexcept {
    stage::ScopedEnvironment preserve;
    const char* diagnostic = std::getenv("CVC5_STEER_API0_DIAGNOSTIC");
    const char* offline = std::getenv("CVC5_STEER_OFFLINE_STUB");
    return diagnostic && offline && std::strcmp(diagnostic, "1") == 0
           && std::strcmp(offline, "1") == 0;
  }();
  return active;
}

struct Clock
{
  uint64_t wall = 0;
  uint64_t cpu = 0;
  bool wallKnown = false;
  bool cpuKnown = false;
};

inline bool clockValue(clockid_t id, uint64_t& value) noexcept
{
  struct timespec t;
  if (::clock_gettime(id, &t) != 0 || t.tv_sec < 0 || t.tv_nsec < 0
      || t.tv_nsec >= 1000000000) return false;
  const uint64_t seconds = static_cast<uint64_t>(t.tv_sec);
  if (seconds > (UINT64_MAX - static_cast<uint64_t>(t.tv_nsec)) / 1000000000ULL)
    return false;
  value = seconds * 1000000000ULL + static_cast<uint64_t>(t.tv_nsec);
  return true;
}

inline Clock clock() noexcept
{
  stage::ScopedEnvironment preserve;
  Clock out;
  out.wallKnown = clockValue(CLOCK_MONOTONIC, out.wall);
  out.cpuKnown = clockValue(CLOCK_PROCESS_CPUTIME_ID, out.cpu);
  return out;
}

struct Counts
{
  int64_t nvars = -1;
  int64_t nclauses = -1;  // Exact Solver::nClauses(): persistent original clauses.
  int64_t frozen = -1;
  int64_t eliminated = -1;
  int64_t frozenScanned = -1;
  int64_t eliminatedScanned = -1;
  int64_t eliminatedStatistic = -1;  // Existing eliminated_vars, not total flags.
  Clock scanBegin;
  Clock scanEnd;
};

template <class Flags>
inline int64_t trueFlags(const Flags& flags) noexcept
{
  int64_t count = 0;
  for (int i = 0; i < flags.size(); ++i) if (flags[i]) ++count;
  return count;
}

// Call only inside enabled() guards. These read-only scans are API0-only work
// inside the query budget; their wall/CPU cost is recorded separately.
template <class Flags>
inline Counts simpCounts(int64_t nvars, int64_t nclauses,
                         const Flags& frozen, const Flags& eliminated,
                         int64_t eliminatedStatistic) noexcept
{
  Counts out;
  out.nvars = nvars;
  out.nclauses = nclauses;
  out.eliminatedStatistic = eliminatedStatistic;
  out.scanBegin = clock();
  out.frozenScanned = frozen.size();
  out.eliminatedScanned = eliminated.size();
  const int64_t frozenTrue = trueFlags(frozen);
  const int64_t eliminatedTrue = trueFlags(eliminated);
  // When simplification is disabled, these arrays need not cover nVars().
  // Partial arrays cannot establish the total frozen/eliminated count.
  if (out.frozenScanned == nvars) out.frozen = frozenTrue;
  if (out.eliminatedScanned == nvars) out.eliminated = eliminatedTrue;
  out.scanEnd = clock();
  return out;
}

inline void optional(stage::Writer<4096>& out, bool known, uint64_t value) noexcept
{
  if (known) out.unsignedInteger(value); else out.literal("null");
}
inline void count(stage::Writer<4096>& out, int64_t value) noexcept
{
  if (value >= 0) out.integer(value); else out.literal("null");
}
inline void boolean(stage::Writer<4096>& out, int value) noexcept
{
  if (value < 0) out.literal("null");
  else if (value) out.literal("true");
  else out.literal("false");
}
inline void delta(stage::Writer<4096>& out, bool known,
                  uint64_t begin, uint64_t end) noexcept
{
  optional(out, known && end >= begin, end - begin);
}

inline void emit(const char* phase, const void* simpContext,
                 const void* solverContext, const Clock& event,
                 const Counts& counts, int doSimp, int turnOffSimp,
                 int useSimplification, int doSimpEffective,
                 const Clock& eliminateBegin = Clock{},
                 const Clock& eliminateEnd = Clock{},
                 int eliminateSuccess = -1) noexcept
{
  if (!enabled()) return;
  stage::ScopedEnvironment preserve;
  const uint64_t start = api::queryStartNs();
  stage::Writer<4096> out;
  out.literal("[steersmt-simp-phase] {\"schema\":\"minisat_pre_core_phase_api0_v1\",\"phase\":").quoted(phase);
  out.literal(",\"pid\":").integer(::getpid());
  out.literal(",\"simp_context\":");
  optional(out, simpContext != nullptr, reinterpret_cast<uintptr_t>(simpContext));
  out.literal(",\"solver_context\":").unsignedInteger(reinterpret_cast<uintptr_t>(solverContext));
  out.literal(",\"frontend_generation_before_event\":").unsignedInteger(api::frontendGeneration());
  out.literal(",\"sparse_sequence_before_event\":").unsignedInteger(api::sparseSequence());
  out.literal(",\"monotonic_ns\":"); optional(out, event.wallKnown, event.wall);
  out.literal(",\"process_cpu_ns\":"); optional(out, event.cpuKnown, event.cpu);
  out.literal(",\"query_start_ns\":"); optional(out, start != 0, start);
  out.literal(",\"query_elapsed_ns\":");
  delta(out, start != 0 && event.wallKnown, start, event.wall);
  out.literal(",\"do_simp\":"); boolean(out, doSimp);
  out.literal(",\"turn_off_simp\":"); boolean(out, turnOffSimp);
  out.literal(",\"use_simplification\":"); boolean(out, useSimplification);
  out.literal(",\"do_simp_effective\":"); boolean(out, doSimpEffective);
  out.literal(",\"nvars\":"); count(out, counts.nvars);
  out.literal(",\"persistent_original_nclauses\":"); count(out, counts.nclauses);
  out.literal(",\"frozen_flags_true_N\":"); count(out, counts.frozen);
  out.literal(",\"eliminated_flags_true_N\":"); count(out, counts.eliminated);
  out.literal(",\"frozen_flags_scanned_N\":"); count(out, counts.frozenScanned);
  out.literal(",\"eliminated_flags_scanned_N\":"); count(out, counts.eliminatedScanned);
  out.literal(",\"eliminated_vars_statistic\":"); count(out, counts.eliminatedStatistic);
  out.literal(",\"flag_scan_wall_ns\":");
  delta(out, counts.scanBegin.wallKnown && counts.scanEnd.wallKnown,
        counts.scanBegin.wall, counts.scanEnd.wall);
  out.literal(",\"flag_scan_process_cpu_ns\":");
  delta(out, counts.scanBegin.cpuKnown && counts.scanEnd.cpuKnown,
        counts.scanBegin.cpu, counts.scanEnd.cpu);
  out.literal(",\"eliminate_begin_monotonic_ns\":"); optional(out, eliminateBegin.wallKnown, eliminateBegin.wall);
  out.literal(",\"eliminate_end_monotonic_ns\":"); optional(out, eliminateEnd.wallKnown, eliminateEnd.wall);
  out.literal(",\"eliminate_begin_process_cpu_ns\":"); optional(out, eliminateBegin.cpuKnown, eliminateBegin.cpu);
  out.literal(",\"eliminate_end_process_cpu_ns\":"); optional(out, eliminateEnd.cpuKnown, eliminateEnd.cpu);
  out.literal(",\"eliminate_wall_ns\":");
  delta(out, eliminateBegin.wallKnown && eliminateEnd.wallKnown,
        eliminateBegin.wall, eliminateEnd.wall);
  out.literal(",\"eliminate_process_cpu_ns\":");
  delta(out, eliminateBegin.cpuKnown && eliminateEnd.cpuKnown,
        eliminateBegin.cpu, eliminateEnd.cpu);
  out.literal(",\"eliminate_success\":"); boolean(out, eliminateSuccess);
  out.literal(",\"API0_only\":true,\"diagnostic_cost_in_query_budget\":true}");
  (void)out.writeLine(api::telemetryFd());
}

}  // namespace cvc5::internal::Minisat::phasediagnostic
#endif
