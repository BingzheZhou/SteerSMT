#ifndef STEERSMT_CVC5_PAPER_CADICAL_OBSERVER_H
#define STEERSMT_CVC5_PAPER_CADICAL_OBSERVER_H

#include <cadical/cadical.hpp>
#include <cerrno>

#include "prop/cadical/paper_gate_bridge.hpp"
#include "prop/cadical/paper_gate_observer.h"

namespace cvc5::internal::prop::paper_gate {

namespace bridge = CaDiCaL::paper_gate_bridge;

class CadicalObservation
{
 public:
  CadicalObservation(CaDiCaL::Solver& solver, const char* frontend) noexcept
      : d_solver(solver),
        d_frontend(frontend),
        d_pid(getpid()),
        d_attached(bridge::attach(&solver, onEvent, this))
  {
  }

  CadicalObservation(const CadicalObservation&) = delete;
  CadicalObservation& operator=(const CadicalObservation&) = delete;

  ~CadicalObservation()
  {
    if (d_attached) bridge::detach(&d_solver, this);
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
      case bridge::Leave: break;
    }
  }

  CaDiCaL::Solver& d_solver;
  const char* d_frontend;
  pid_t d_pid;
  Monitor d_monitor;
  bool d_active = false;
  bool d_attached;
};

}  // namespace cvc5::internal::prop::paper_gate

#endif
