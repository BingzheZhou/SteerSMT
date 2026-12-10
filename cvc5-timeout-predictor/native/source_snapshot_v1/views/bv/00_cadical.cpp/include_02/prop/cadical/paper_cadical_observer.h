#ifndef STEERSMT_CVC5_PAPER_CADICAL_OBSERVER_H
#define STEERSMT_CVC5_PAPER_CADICAL_OBSERVER_H

#include <cadical/cadical.hpp>
#include <cerrno>

#include "prop/cadical/paper_gate_bridge.hpp"
#include "prop/cadical/phase_continuous.h"

namespace cvc5::internal::prop::paper_gate {

namespace bridge = CaDiCaL::paper_gate_bridge;

class CadicalObservation
{
 public:
  CadicalObservation(CaDiCaL::Solver& solver, const char* frontend) noexcept
      : d_solver(solver),
        d_frontend(frontend),
        d_pid(getpid()),
        d_watchContinuous(std::strcmp(frontend, "eager_bv") == 0 &&
                          eagerPhaseContinuousEnabled()),
        d_attached(false)
  {
    if (d_watchContinuous)
    {
      const auto config = phaseCoverageConfig();
      if (config.fd >= 0) d_coverage.preAttach(&d_solver, nowNs(), config);
    }
    d_attached = bridge::attach(&solver, onEvent, this);
    if (d_coverage.enabled()) d_coverage.postAttach(d_attached, nowNs());
  }

  CadicalObservation(const CadicalObservation&) = delete;
  CadicalObservation& operator=(const CadicalObservation&) = delete;

  ~CadicalObservation()
  {
    if (!d_coverage.enabled())
    {
      if (d_attached) bridge::detach(&d_solver, this);
      return;
    }
    d_coverage.preDetach(nowNs());
    const auto& prior = bridge::attachment;
    const bool expected = d_attached && prior.solver == &d_solver && prior.context == this
                          && prior.owner == nullptr && !prior.active;
    if (d_attached) bridge::detach(&d_solver, this);
    const auto& after = bridge::attachment;
    const bool cleared = expected && after.solver == nullptr && after.context == nullptr
                         && after.owner == nullptr && after.callback == nullptr && !after.active;
    d_coverage.postDetach(cleared,nowNs());
  }

 private:
  struct ErrnoGuard
  {
    int saved = errno;
    ~ErrnoGuard() { errno = saved; }
  };

  static void onEvent(void* context,
                      bridge::Event kind,
                      unsigned level) noexcept
  {
    static_cast<CadicalObservation*>(context)->record(kind, level);
  }

  void record(bridge::Event kind,
              unsigned level) noexcept
  {
    if (d_watchContinuous)
    {
      ErrnoGuard preserveErrno;
      recordContinuous(kind, level);
    }
    if (kind == bridge::Leave)
    {
      d_active = false;
      return;
    }
    if (!d_active && kind != bridge::Enter) return;
    ErrnoGuard preserveErrno;
    const uint64_t now = nowNs();
    if (!now)
    {
      d_active = false;
      return;
    }
    switch (kind)
    {
      case bridge::Enter:
        d_monitor.reset(now);
        d_monitor.onDecisionLevel(now, level);
        d_active = true;
        break;
      case bridge::Conflict: d_monitor.onConflict(now); break;
      case bridge::Restart: d_monitor.onRestart(now); break;
      case bridge::Level: d_monitor.onDecisionLevel(now, level); break;
      case bridge::Safe: {
        const Evidence e = d_monitor.evaluate(now, level);
        if (e.fresh && e.ready && getpid() == d_pid)
        {
          emit(d_frontend, &d_solver, e);
        }
        break;
      }
      case bridge::Leave:
      case bridge::StructureBoundary: break;
    }
  }

  void recordContinuous(bridge::Event kind, unsigned level) noexcept
  {
    if (getpid() != d_pid) return;
    const uint64_t now = nowNs();
    if (d_coverage.enabled()) d_coverage.beforeEvent(now);
    if (!now)
    {
      d_continuous.structureBoundary();
      return;
    }
    switch (kind)
    {
      case bridge::Enter: d_continuous.enter(now, level); break;
      case bridge::Leave: d_continuous.leave(now, level); break;
      case bridge::Conflict: d_continuous.conflict(now); break;
      case bridge::Restart: d_continuous.restart(now); break;
      case bridge::Level: d_continuous.recordLevel(now, level); break;
      case bridge::Safe: {
        bool knownSkip = false;
        auto value = d_continuous.safePoint(now, level, d_coverage.enabled() ? &knownSkip : nullptr);
        if (d_coverage.enabled() && (!value.counts.fresh || !value.counts.ready)) d_coverage.skip(knownSkip);
        emitPhaseContinuous(&d_solver, value, d_coverage.enabled() ? &d_coverage : nullptr);
        break;
      }
      case bridge::StructureBoundary: d_continuous.structureBoundary(); break;
    }
    if (d_coverage.enabled()) d_coverage.lifecycle(d_continuous.generation(), kind == bridge::Restart, now);
  }

  CaDiCaL::Solver& d_solver;
  const char* d_frontend;
  pid_t d_pid;
  const bool d_watchContinuous;
  PhaseContinuous d_continuous;
  PhaseCoverage d_coverage;
  Monitor d_monitor;
  bool d_active = false;
  bool d_attached;
};

}  // namespace cvc5::internal::prop::paper_gate

#endif
