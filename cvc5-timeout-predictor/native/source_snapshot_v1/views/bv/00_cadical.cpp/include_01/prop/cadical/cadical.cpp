/******************************************************************************
 * This file is part of the cvc5 project.
 *
 * Copyright (c) 2009-2026 by the authors listed in the file AUTHORS
 * in the top-level source directory and their institutional affiliations.
 * All rights reserved.  See the file COPYING in the top-level source
 * directory for licensing information.
 * ****************************************************************************
 *
 * Wrapper for CaDiCaL SAT Solver.
 *
 * Implementation of the CaDiCaL SAT solver for cvc5 (bit-vectors).
 */

#include "prop/cadical/cadical.h"

#include <cadical/cadical.hpp>
#include <cstdint>
#include <memory>
#include <optional>

#include "base/check.h"
#include "options/base_options.h"
#include "options/main_options.h"
#include "options/options.h"
#include "options/smt_options.h"
#include "options/proof_options.h"
#include "prop/cadical/cdclt_propagator.h"
#include "prop/cadical/bv_shadow.h"
#include "prop/cadical/bv_steer.h"
#include "prop/cadical/joint_cover_host.h"
#include "prop/cadical/native_lemma_scope.h"
#include "prop/cadical/paper_cadical_observer.h"
#include "prop/cadical/bv_before_sat_resource_hooks.h"
#include "prop/cadical/phase_direct_registry.h"
#include "prop/cadical/steer_hook.h"
#include "prop/cadical/proof_tracer.h"
#include "prop/cadical/util.h"
#include "prop/sat_solver_types.h"
#include "prop/theory_proxy.h"
#include "theory/shared_terms_database.h"
#include "util/resource_manager.h"
#include "util/statistics_registry.h"
#include "util/string.h"

namespace cvc5::internal::prop {
using namespace cadical;

namespace paper_gate {

extern "C" CVC5_EXPORT void cvc5SteerBvDirectTerminalV1() noexcept
{
  const auto cfg = phaseCoverageConfig();
  if (cfg.fd < 0 || !eagerPhaseContinuousEnabled())
  {
    return;
  }
  const int saved = errno;
  const long pid = static_cast<long>(getpid());
  const long tid = syscall(SYS_gettid);
  const uint64_t observed = nowNs();
  if (pid == tid && observed >= cfg.queryStart)
  {
    const auto& tap = bridge::attachment;
    const bool detached = tap.solver == nullptr && tap.owner == nullptr
                          && tap.callback == nullptr && tap.context == nullptr
                          && !tap.active;
    char message[384];
    const int n = std::snprintf(
        message, sizeof(message),
        "{\"v\":1,\"control\":\"bv_direct_registry\",\"event\":\"driver_terminal_qfbv\","
        "\"pid\":%ld,\"tid\":%ld,\"query_start_ns\":%" PRIu64
        ",\"observed_ns\":%" PRIu64 ",\"lifetime_high\":%" PRIu64
        ",\"no_active_attachment\":%s,\"route_success\":true}",
        pid, tid, cfg.queryStart, observed, PhaseCoverage::lifetimeHigh(),
        detached ? "true" : "false");
    if (n > 0 && static_cast<size_t>(n) < sizeof(message))
    {
      (void)send(cfg.fd, message, static_cast<size_t>(n), MSG_DONTWAIT | MSG_NOSIGNAL);
    }
  }
  errno = saved;
}

}  // namespace paper_gate

namespace {
// No CadicalSolver layout change, and no Node lifetime beyond its solver.
struct BvShadowContext
{
  bvshadow::Observer observer;
  std::unordered_map<Node, SatLiteral> atoms;
  std::unique_ptr<bvsteer::Frontend> frontend;
};
std::unordered_map<const CadicalSolver*, BvShadowContext> bvShadowContexts;
}

/* -------------------------------------------------------------------------- */

class ClauseLearner : public CaDiCaL::Learner
{
 public:
  ClauseLearner(TheoryProxy& proxy, int32_t clause_size)
      : d_proxy(proxy), d_max_clause_size(clause_size)
  {
  }
  ~ClauseLearner() override {}

  bool learning(int size) override
  {
    return d_max_clause_size == 0 || size <= d_max_clause_size;
  }

  void learn(int lit) override
  {
    if (lit)
    {
      SatLiteral slit = toSatLiteral(lit);
      d_clause.push_back(slit);
    }
    else
    {
      d_proxy.notifySatClause(d_clause);
      d_clause.clear();
    }
  }

 private:
  TheoryProxy& d_proxy;
  /** Intermediate literals buffer. */
  std::vector<SatLiteral> d_clause;
  /** Maximum size of clauses to get notified about. */
  int32_t d_max_clause_size;
};

CadicalSolver::CadicalSolver(Env& env,
                             StatisticsRegistry& registry,
                             const std::string& name)
    : EnvObj(env),
      d_solver(new CaDiCaL::Solver()),
      d_context(context()),
      // Note: CaDiCaL variables start with index 1 rather than 0 since negated
      //       literals are represented as the negation of the index.
      d_nextVarIdx(1),
      d_inSatMode(false),
      d_statistics(registry, name)
{
}

void CadicalSolver::initialize()
{
  d_solver->set("quiet", 1);  // CaDiCaL is verbose by default

  if (!d_propagator && bvShadowEnabled())
  {
    auto& context = bvShadowContexts.try_emplace(this).first->second;
    context.frontend.reset(new bvsteer::Frontend(*d_solver, context.atoms));
  }

  // walk and lucky phase do not use the external propagator, disable for now
  if (d_propagator)
  {
    d_solver->set("walk", 0);
    d_solver->set("lucky", 0);
    // ilb currently does not play well with user propagators
    d_solver->set("ilb", 0);
    d_solver->set("ilbassumptions", 0);
    d_solver->connect_fixed_listener(d_propagator.get());
    d_solver->connect_external_propagator(d_propagator.get());
  }

  d_true = newVar(false, true);
  d_false = newVar(false, true);
  d_solver->clause(toCadicalVar(d_true));
  d_solver->clause(-toCadicalVar(d_false));
}

CadicalSolver::~CadicalSolver()
{
  if (bvShadowEnabled()) bvShadowContexts.erase(this);
  if (d_proof_tracer != nullptr)
  {
    d_solver->disconnect_proof_tracer(d_proof_tracer.get());
  }
}

/**
 * Terminator class that notifies CaDiCaL to terminate when the resource limit
 * is reached (used for resource limits specified via --rlimit or --tlimit).
 */
class ResourceLimitTerminator : public CaDiCaL::Terminator
{
 public:
  ResourceLimitTerminator(ResourceManager& resmgr, CadicalSolver& solver)
      : d_resmgr(resmgr), d_solver(solver) {}

  bool terminate() override
  {
    d_resmgr.spendResource(Resource::BvSatStep);
    if (d_resmgr.out()) return true;
    d_solver.pollBvShadow();
    return d_solver.pollBvSteer() || d_resmgr.out();
  }
  bool resourceOut() const { return d_resmgr.out(); }

 private:
  ResourceManager& d_resmgr;
  CadicalSolver& d_solver;
};

void CadicalSolver::setResourceLimit(ResourceManager* resmgr)
{
  d_terminator.reset(new ResourceLimitTerminator(*resmgr, *this));
  d_solver->connect_terminator(d_terminator.get());
}

SatValue CadicalSolver::_solve(const std::vector<SatLiteral>& assumptions)
{
  namespace lh = ::steersmt::lemmahandoff;
  const auto& option = d_env.getOptions();
  const void* handoffContext = d_propagator
      ? static_cast<const void*>(d_propagator.get()) : static_cast<const void*>(d_solver.get());
  lh::NativeSolveGuard handoffSearch(handoffContext,
      (!d_propagator || (assumptions.empty() && d_propagator->activation_literals().empty()))
      && !option.base.incrementalSolving && !option.smt.produceProofs && !option.smt.produceUnsatCores);
  if (d_propagator)
  {
    Trace("cadical::propagator") << "solve start" << std::endl;
    d_propagator->renotify_fixed();
  }
  TimerStat::CodeTimer codeTimer(d_statistics.d_solveTime);
  d_assumptions.clear();
  if (d_propagator)
  {
    // Assume activation literals for all active user levels.
    for (const auto& lit : d_propagator->activation_literals())
    {
      Trace("cadical::propagator")
          << "assume activation lit: " << ~lit << std::endl;
      d_solver->assume(toCadicalLit(~lit));
    }
  }
  SatValue res;
  for (const SatLiteral& lit : assumptions)
  {
    if (d_propagator)
    {
      Trace("cadical::propagator") << "assume: " << lit << std::endl;
    }
    d_solver->assume(toCadicalLit(lit));
    d_assumptions.push_back(lit);
  }
  if (d_propagator)
  {
    steer::invalidateSparseLiaHistory("cdclt_native_solve_begin"); // New native solve is a fresh sparse history.
    d_propagator->in_search(true);
  }
  bvsteer::Frontend* bvFrontend = nullptr;
  if (bvShadowEnabled() && !d_propagator)
  {
    auto it = bvShadowContexts.find(this);
    if (it != bvShadowContexts.end()) bvFrontend = it->second.frontend.get();
  }
  if (bvFrontend) bvFrontend->beginSolve(d_nextVarIdx - 1, d_assumptions);
  while (true)
  {
    pollBvShadow("solve_begin", true);
    if (bvFrontend) bvFrontend->noteNativeSolve();
    {
      std::optional<paper_gate::CadicalObservation> observation;
      if (paper_gate::enabled() && !steer::guidedChild())
      {
        if (!d_propagator)
        {
          paper_gate::before_sat::mark(paper_gate::before_sat::Stage::EAGER_SAT);
        }
        observation.emplace(*d_solver, d_propagator ? "cadical_cdclt" : "eager_bv");
      }
      res = toSatValue(d_solver->solve());
    }
    if (res == SAT_VALUE_TRUE
        && !lh::satSatisfies(handoffContext, [this](int lit) { return d_solver->val(lit) == lit; })) {
      std::cout << "unknown" << std::endl;
      _exit(1);
    }
    // V31: external CDCL(T) clauses still use the native import path. In the
    // opt-in guided child also require actual AND-of-OR/complement model truth.
    if (res == SAT_VALUE_TRUE && d_propagator && steer::enabled()
        && ::steersmt::jointcover::enabled()
        && steer::guidedChild())
    {
      namespace jc = ::steersmt::jointcover;
      const auto& assignment=jc::childAssignment();
      bool accepted=false;
      try {
        accepted=assignment.active&&assignment.installed
          &&assignment.plan.scope.backend==jc::Backend::CadicalCdclt
          &&assignment.plan.scope.context==reinterpret_cast<uintptr_t>(d_propagator.get())
          &&jc::modelSatisfies(assignment.plan,assignment.branch,[&](int literal) {
            const int value=d_solver->val(literal);
            return value==literal?jc::Truth::True:value==-literal?jc::Truth::False:jc::Truth::Unknown;
          });
      } catch(...) {accepted=false;}
      jc::emitModelCheck(assignment,accepted);
      if(!accepted){std::cout<<"unknown"<<std::endl;_exit(1);}
    }
    if (bvFrontend) bvFrontend->nativeReturned(res);
    pollBvShadow("solve_end", true);
    if (res == SAT_VALUE_UNKNOWN && bvFrontend && bvFrontend->commitPending())
    {
      // Only the assigned guided child asked for this UNKNOWN. A real resource limit
      // always wins; no add/fork is performed while the native API is SOLVING.
      auto* limit = static_cast<ResourceLimitTerminator*>(d_terminator.get());
      if (!limit || limit->resourceOut())
      { bvFrontend->rejectPending("guided_native_resource_exhausted"); }
      bvFrontend->commitAtUnknownBoundary();
      if (limit->resourceOut()
          || steer::effectiveRemainingSeconds() <= 0)
      { bvFrontend->rejectPending("guided_reentry_budget_expired"); }
      // Native assumptions are per solve and were cleared on the prior call.
      for (const auto& literal : d_assumptions)
        d_solver->assume(toCadicalLit(literal));
      continue;
    }
    if (bvFrontend) bvFrontend->nativeFinished();
    break;
  }
  if (d_propagator)
  {
    Assert(res != SAT_VALUE_TRUE || d_propagator->done());
    Trace("cadical::propagator") << "solve done: " << res << std::endl;
    d_propagator->in_search(false);
    steer::invalidateSparseLiaHistory("cdclt_native_solve_end"); // Solve/reset boundary cannot retain an anchor.
  }
  ++d_statistics.d_numSatCalls;
  d_inSatMode = (res == SAT_VALUE_TRUE);
  handoffSearch.noteNativeResult(res == SAT_VALUE_FALSE);
  return res;
}

/* SatSolver Interface ------------------------------------------------------ */

bool CadicalSolver::bvShadowEnabled()
{ return steer::enabled() && (bvshadow::settings.enabled || steer::asyncEnabled()); }

void CadicalSolver::registerBvShadowAtom(Node atom, SatLiteral literal)
{
  if (!bvShadowEnabled() || d_propagator) return;
  auto it = bvShadowContexts.find(this);
  if (it == bvShadowContexts.end()) return;
  // Existing word-atom equivalence or display-only extract/bit projection.
  // The literal already exists; never ensureLiteral(), freeze(), or observe.
  it->second.atoms.emplace(atom, literal);
}

void CadicalSolver::setBvSteerAssertions(const std::vector<Node>& assertions,const std::string& logic)
{
  if (!bvShadowEnabled() || d_propagator) return;
  const auto it = bvShadowContexts.find(this);
  if (it != bvShadowContexts.end() && it->second.frontend)
    it->second.frontend->setAssertions(assertions,logic);
}

bool CadicalSolver::pollBvSteer()
{
  if (!bvShadowEnabled() || d_propagator) return false;
  const auto it = bvShadowContexts.find(this);
  return it != bvShadowContexts.end() && it->second.frontend
      && it->second.frontend->poll();
}

void CadicalSolver::pollBvShadow(const char* event, bool force)
{
  if (!bvshadow::settings.enabled || d_propagator) return;
  auto it = bvShadowContexts.find(this);
  if (it == bvShadowContexts.end()) return;
  if (it->second.frontend) return; // The v2 frontend emits phase-aware samples.
  auto& context = it->second;
  const uint64_t now = bvshadow::monotonicNs();
  if (!context.observer.due(now, force)) return;
  const auto snapshot = d_solver->steer_search_snapshot();
  context.observer.emit(snapshot, now, reinterpret_cast<uintptr_t>(this),
                        context.atoms.size(), event, d_nextVarIdx - 1);
}

ClauseId CadicalSolver::addClause(const SatClause& clause, bool removable)
{
  if (d_propagator && TraceIsOn("cadical::propagator"))
  {
    Trace("cadical::propagator") << "addClause (" << removable << "):";
    SatLiteral alit = d_propagator->current_activation_lit();
    if (alit != undefSatLiteral)
    {
      Trace("cadical::propagator") << " " << alit;
    }
    for (const SatLiteral& lit : clause)
    {
      Trace("cadical::propagator") << " " << lit;
    }
    Trace("cadical::propagator") << " 0" << std::endl;
  }
  if (d_propagator)
  {
    d_propagator->add_clause(clause);
  }
  else
  {
    for (const SatLiteral& lit : clause)
    {
      d_solver->add(toCadicalLit(lit));
    }
    d_solver->add(0);
  }
  ++d_statistics.d_numClauses;
  return ClauseIdError;
}

SatVariable CadicalSolver::newVar(bool isTheoryAtom, CVC5_UNUSED bool canErase)
{
  ++d_statistics.d_numVariables;
  if (d_propagator)
  {
    d_propagator->add_new_var(d_nextVarIdx, isTheoryAtom);
  }
  return d_nextVarIdx++;
}

SatVariable CadicalSolver::trueVar() { return d_true; }

SatVariable CadicalSolver::falseVar() { return d_false; }

SatValue CadicalSolver::solve() { return _solve({}); }

SatValue CadicalSolver::solve(long unsigned int&)
{
  Unimplemented() << "Setting limits for CaDiCaL not supported yet";
  return SatValue::SAT_VALUE_UNKNOWN;
};

SatValue CadicalSolver::solve(const std::vector<SatLiteral>& assumptions)
{
  return _solve(assumptions);
}

bool CadicalSolver::setPropagateOnly()
{
  d_solver->limit("decisions", 0); /* Gets reset after next solve() call. */
  return true;
}

void CadicalSolver::getUnsatAssumptions(std::vector<SatLiteral>& assumptions)
{
  for (const SatLiteral& lit : d_assumptions)
  {
    if (d_solver->failed(toCadicalLit(lit)))
    {
      assumptions.push_back(lit);
    }
  }
}

void CadicalSolver::interrupt() { d_solver->terminate(); }

SatValue CadicalSolver::value(SatLiteral l) { return d_propagator->value(l); }

SatValue CadicalSolver::modelValue(SatLiteral l)
{
  Assert(d_inSatMode);
  auto val = d_solver->val(toCadicalVar(l.getSatVariable()));
  return toSatValueLit(l.isNegated() ? -val : val);
}

bool CadicalSolver::ok() const { return d_inSatMode; }

CadicalSolver::Statistics::Statistics(StatisticsRegistry& registry,
                                      const std::string& prefix)
    : d_numSatCalls(registry.registerInt(prefix + "cadical::calls_to_solve")),
      d_numVariables(registry.registerInt(prefix + "cadical::variables")),
      d_numClauses(registry.registerInt(prefix + "cadical::clauses")),
      d_solveTime(registry.registerTimer(prefix + "cadical::solve_time"))
{
}

/* CDCLTSatSolver Interface ------------------------------------------------- */

void CadicalSolver::initialize(TheoryProxy* theoryProxy)
{
  d_proxy = theoryProxy;
  d_propagator.reset(new CadicalPropagator(
      theoryProxy, d_context, *d_solver, statisticsRegistry()));
  if (!d_env.getPlugins().empty())
  {
    d_clause_learner.reset(new ClauseLearner(*theoryProxy, 0));
    d_solver->connect_learner(d_clause_learner.get());
  }

  if (d_env.isSatProofProducing())
  {
    d_proof_tracer.reset(new ProofTracer(*d_propagator));
    d_solver->connect_proof_tracer(d_proof_tracer.get(), true);
  }

  initialize();
}

void CadicalSolver::attachProofManager(CVC5_UNUSED PropPfManager* ppm)
{
  // not implemented yet
}

void CadicalSolver::push()
{
  d_context->push();  // SAT context for cvc5
  // Push new user level
  d_propagator->user_push();
  // Set new activation literal for pushed user level
  // Note: This happens after the push to ensure that the activation literal's
  // introduction level is the current user level.
  SatVariable alit = newVar(false, true);
  d_propagator->set_activation_lit(alit);
}

uint32_t CadicalSolver::getAssertionLevel() const
{
  Assert(d_propagator);
  return d_propagator->current_user_level();
}

void CadicalSolver::pop()
{
  d_context->pop();  // SAT context for cvc5
  d_propagator->user_pop();
  // CaDiCaL issues notify_backtrack(0) when done, we don't have to call this
  // explicitly here
}

void CadicalSolver::resetTrail()
{
  // Reset SAT context to decision level 0
  d_propagator->notify_backtrack(0);
}

void CadicalSolver::preferPhase(SatLiteral lit)
{
  Trace("cadical::propagator") << "phase: " << lit << std::endl;
  d_propagator->phase(lit);
}

bool CadicalSolver::isDecision(SatVariable var) const
{
  return d_solver->is_decision(toCadicalVar(var));
}

bool CadicalSolver::isFixed(SatVariable var) const
{
  if (d_propagator)
  {
    return d_propagator->is_fixed(var);
  }
  return d_solver->fixed(toCadicalVar(var));
}

std::vector<SatLiteral> CadicalSolver::getDecisions() const
{
  std::vector<SatLiteral> decisions;
  for (SatLiteral lit : d_propagator->get_decisions())
  {
    if (lit != undefSatLiteral)
    {
      decisions.push_back(lit);
    }
  }
  return decisions;
}

std::vector<Node> CadicalSolver::getOrderHeap() const { return {}; }

std::shared_ptr<ProofNode> CadicalSolver::getProof()
{
  if (d_proof_tracer)
  {
    ProofNodeManager* pnm = d_env.getProofNodeManager();
    NodeManager* nm = d_env.getNodeManager();
    return d_proof_tracer->get_chain_resolution_proof(pnm, nm, d_proxy);
  }
  return nullptr;
}

/* -------------------------------------------------------------------------- */
}  // namespace cvc5::internal::prop
