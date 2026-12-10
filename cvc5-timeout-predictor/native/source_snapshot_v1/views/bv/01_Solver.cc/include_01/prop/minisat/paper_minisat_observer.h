#ifndef CVC5__PROP__MINISAT__PAPER_MINISAT_OBSERVER_H
#define CVC5__PROP__MINISAT__PAPER_MINISAT_OBSERVER_H

#include <cerrno>
#include <memory>
#include <new>
#include <unistd.h>

#include "prop/cadical/paper_gate_observer.h"
#include "prop/cadical/paper_timeout_gate.h"

namespace cvc5::internal::prop::paper_minisat {

class SolveObservation;
inline thread_local SolveObservation* activeSolve = nullptr;

// Own only the current native solve. A fork may inherit a search stack but
// must never report that stack as the original worker.
class SolveObservation {
 public:
  explicit SolveObservation(const void* solver) noexcept
      : d_solver(solver), d_previous(activeSolve)
  {
    activeSolve = this;
    if (!paper_gate::enabled())
    {
      return;
    }
    const int savedErrno = errno;
    const auto now = paper_gate::nowNs();
    if (now)
    {
      d_pid = getpid();
      d_monitor.reset(new (std::nothrow) paper_gate::Monitor());
      if (d_monitor)
      {
        d_monitor->reset(now);
      }
    }
    errno = savedErrno;
  }

  SolveObservation(const SolveObservation&) = delete;
  SolveObservation& operator=(const SolveObservation&) = delete;

  ~SolveObservation() { activeSolve = d_previous; }

  bool matches(const void* solver) const noexcept
  {
    return d_solver == solver && d_monitor != nullptr;
  }

  template <typename Event>
  void observe(Event action) noexcept
  {
    const int savedErrno = errno;
    if (d_pid != getpid())
    {
      d_monitor.reset();
    }
    else if (const auto now = paper_gate::nowNs())
    {
      action(*d_monitor, now);
    }
    else
    {
      // A clock failure would invalidate exact event counts from this solve.
      d_monitor.reset();
    }
    errno = savedErrno;
  }

 private:
  const void* const d_solver;
  SolveObservation* const d_previous;
  pid_t d_pid = 0;
  std::unique_ptr<paper_gate::Monitor> d_monitor;
};

inline bool active(const void* solver) noexcept
{
  return activeSolve && activeSolve->matches(solver);
}

inline void observeConflict(const void* solver) noexcept
{
  if (active(solver))
  {
    activeSolve->observe(
        [](paper_gate::Monitor& monitor, uint64_t now) { monitor.onConflict(now); });
  }
}

inline void observeLevel(const void* solver, uint32_t level) noexcept
{
  if (active(solver))
  {
    activeSolve->observe([level](paper_gate::Monitor& monitor, uint64_t now) {
      monitor.onDecisionLevel(now, level);
    });
  }
}

inline void observeRestart(const void* solver) noexcept
{
  if (active(solver))
  {
    activeSolve->observe(
        [](paper_gate::Monitor& monitor, uint64_t now) { monitor.onRestart(now); });
  }
}

inline void observeSafe(const void* solver, uint32_t level) noexcept
{
  if (active(solver))
  {
    activeSolve->observe([solver, level](paper_gate::Monitor& monitor, uint64_t now) {
      const auto evidence = monitor.evaluate(now, level);
      if (evidence.fresh && evidence.ready)
      {
        paper_gate::emit("minisat_cdclt", solver, evidence);
      }
    });
  }
}

}  // namespace cvc5::internal::prop::paper_minisat

#endif
