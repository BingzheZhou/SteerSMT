// MiniSat frontend: fork the unmodified search at a clean nonfinal poll.
// Only guided children unwind; permanent clauses are installed at the wrapper.
#ifndef CVC5_PROP_MINISAT_STEER_ASYNC_H
#define CVC5_PROP_MINISAT_STEER_ASYNC_H
#include "prop/minisat/minisat.h"
#include "prop/minisat/cached_snapshot_clauses.h"
#include "expr/type_node.h"
#include "expr/node_manager_attributes.h"
#include "prop/theory_proxy.h"
#include "prop/cadical/steer_async_api.h"
#include "prop/cadical/native_attribution_clock.h"
#include <string_view>
#include "prop/cadical/steer_clause_parser.h"
#include "prop/cadical/accepted_candidate_budget.h"
#include "prop/guided_verification_budget.h"
#include "prop/cadical/restart_handoff.h"
#include "prop/cadical/late_verified_lemma_import.h"
#include "prop/cadical/joint_cover_host.h"
#include "prop/cadical/sparse_lia_gate.h"
#include "prop/cadical/postclaim_observation.h"
#include "prop/cadical/lazy_observation.h"
#include "prop/cadical/async_fork.h"
#include "prop/cadical/llm_ipc.h"
#include "prop/cadical/focus_snapshot.h"
#include "prop/cadical/bounded_formula.h"
#include "prop/cadical/timeout_probe.h"
#include "util/bitvector.h"
#include "util/rational.h"
#include <array>
#include <cmath>
#include <cstdlib>
#include <set>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <thread>
#include <type_traits>
#include <sys/prctl.h>
#include <sys/wait.h>

namespace cvc5::internal::prop {
namespace msapi = steer;
namespace lh = ::steersmt::lemmahandoff;
namespace ac = ::steersmt::attribution;
class MinisatSteerFrontend
{
 public:
  MinisatSteerFrontend(MinisatSatSolver& wrapper, Minisat::SimpSolver& solver,
                      TheoryProxy& proxy)
      : d_wrapper(wrapper), d_solver(solver), d_proxy(proxy),
        d_gate(new ::steersmt::StallGate(msapi::stallConfig())) {}
  ~MinisatSteerFrontend() { d_request.reset(); }

  // Isolate observer/helper failures from native propagation/theory exceptions.
  void beginWrapperCall(){guardObservation([&]{beginWrapperCallImpl();});}
  void endWrapperCall(){guardObservation([&]{endWrapperCallImpl();});}
  void beginNativeSolve(){guardObservation([&]{beginNativeSolveImpl();});}
  void beforePropagate(){guardObservation([&]{beforePropagateImpl();});}
  bool poll(bool clean,bool finalCheck=false){bool result=false;guardObservation([&]{result=pollImpl(clean,finalCheck);});return result;}
  void nativeReturned(bool controlled){guardObservation([&]{nativeReturnedImpl(controlled);});}
  void commitAtWrapperBoundary(){try{commitAtWrapperBoundaryImpl();}catch(...){branchUnknown("guided_wrapper_exception");}}

  void beginWrapperCallImpl()
  {
    d_handoff.reset();
    if(d_request)finishRequest("new_wrapper_call_response_discarded");
    d_epoch=now();identity(d_epoch);
    if(!d_configLogged){
      d_configLogged=true;
      nlohmann::json config={{"schema_version","cvc5_minisat_config_v8"},{"pid",getpid()},
        {"context",reinterpret_cast<uintptr_t>(&d_solver)},{"mode",msapi::asyncEnabled()?"async":"shadow"},
        {"minisat_gate_channels",{"legacy_rate_drop","sparse_lia_aggregate_v2"}},
        {"sparse_connected",true},{"sparse_requires_input_and_native_logic","QF_LIA"},
        {"native_restarts_available",false},{"async_implementation_connected",true},
        {"api_connected",msapi::asyncEnabled()},{"real_http_enabled",msapi::asyncEnabled()&&!msapi::offlineStub()},
        {"offline_stub",msapi::offlineStub()},{"one_global_claim",true},{"fork_before_unwind",true},{"unguided_preserves_search",true},
        {"input_logic_metadata",inputLogic()},
        {"observation_policy",::steersmt::postclaimObservationPolicy()},
        {"observation_source_release",::steersmt::postclaimObservationSource()}};
      msapi::emitEvent("[steersmt-minisat-config] "+config.dump());
    }
  }
  void endWrapperCallImpl()
  {
    if(d_request)finishRequest("native_finished_response_discarded");
    msapi::invalidateSparseLiaHistory("minisat_wrapper_call_end");
  }
  void beginNativeSolveImpl()
  {
    if(d_request) finishRequest("new_native_solve_response_discarded");
    d_epoch=now();d_lastSample=0;d_first=true;
    d_cheapPoll=0;d_cheapPollUntil=0;
    msapi::invalidateSparseLiaHistory("minisat_native_solve_begin");
    identity(d_epoch);
  }
  void beforePropagateImpl()
  {
    if(!d_first)return;
    const auto t=now();identity(t);
    if(d_first){d_first=false;sample(t,false,"before_first_propagate");}
  }
  bool pollImpl(bool nativeClean,bool finalCheck)
  {
    if(finalCheck && !d_offlineFinalWaited && msapi::offlineStub()) {
      d_offlineFinalWaited=true;
      const auto delay=std::min(500UL,std::strtoul(env("CVC5_STEER_STUB_FINAL_WAIT_MS","0"),nullptr,10));
      if(delay){msapi::emitEvent("[steersmt-minisat] OFFLINE_FINAL_BOUNDARY_WAIT commit_allowed=0");
        std::this_thread::sleep_for(std::chrono::milliseconds(delay));}
    }
    const auto t=now();
    // The retained unguided receiver must be polled before the one-shot helper
    // and cheap-poll exits. No final SAT cache or dirty propagation is changed.
    if(d_handoff.poll(&d_solver,nativeClean&&!finalCheck&&locallyClean()
         &&msapi::effectiveRemainingSeconds()>=::steersmt::lateverifiedimport::minimumRemainingSeconds(msapi::stallConfig().min_branch_budget_s),
         t,[this](int variable){return handoffAtomId(variable);},
         secondLemmaRestartEnabled()))return true;
    // BEGIN_V15_CHEAP_POLL: immutable query environment; no per-callback getenv.
    static const bool forcedOfflineGate=msapi::offlineStub()
      &&!std::strcmp(env("CVC5_STEER_STUB_FORCE_GATE"),"1");
    if(::steersmt::skipThrottledMinisatPoll(bool(d_request),d_first,forcedOfflineGate,
         msapi::requestClaimed(),msapi::frontendGeneration(),d_generation,t,d_cheapPoll,d_cheapPollUntil))
      return false;
    identity(t);
    d_cheapPoll=t;
    d_cheapPollUntil=::steersmt::minisatCheapPollUntilNs(t,d_lastSample,elapsed(t),
        msapi::effectiveRemainingSeconds(),msapi::stallConfig());
    // END_V15_CHEAP_POLL
    const bool safe=nativeClean && locallyClean();
    if(d_request && (!d_lastPoll || t-d_lastPoll>=20000000ULL))
    {
      d_lastPoll=t;
      const auto result=d_request->pollResult();
      if(result.status!=::steersmt::AsyncForkRequest::Status::Pending
         &&result.status!=::steersmt::AsyncForkRequest::Status::Ready)
      { attributionEvent(ac::Event::RESPONSE_FAILED);d_response.apiError=true;finishRequest("helper_failed_"+result.reason); }
      else if(result.status==::steersmt::AsyncForkRequest::Status::Ready && safe)
      {
        if(d_requestEpoch!=d_epoch || d_requestGeneration!=d_generation)
        {attributionEvent(ac::Event::RESPONSE_FAILED);finishRequest("stale_identity_response_discarded");return false;}
        if(!::steersmt::decodeResponse(result.payload,d_response,d_latency))
        {attributionEvent(ac::Event::RESPONSE_FAILED);d_response.apiError=true;finishRequest("invalid_ipc");return false;}
        attributionEvent(d_response.valid&&!d_response.apiError?ac::Event::RESPONSE_OBSERVED:ac::Event::RESPONSE_FAILED);
        if(msapi::effectiveRemainingSeconds()<msapi::stallConfig().min_branch_budget_s)
        {finishRequest("insufficient_branch_budget");return false;}
        std::map<std::string,int> valid;
        for(const auto& entry:d_allowed)
          if(validAtom(entry.second-1) && d_proxy.steerMappedNode(SatLiteral(entry.second-1))==d_nodes.at(entry.second))
            valid.insert(entry);
        std::set<std::vector<int>> seen;
        const auto candidateBudget=(d_response.valid&&!d_response.apiError)
            ?::cvc5::internal::prop::steer::candidatebudget::read()
            : ::cvc5::internal::prop::steer::candidatebudget::Settings{};
        if(d_response.valid&&!d_response.apiError&&candidateBudget.valid)for(const auto& lemma:d_response.lemmas)
        {
          auto candidate=msapi::clause(lemma.clause,valid);
          if(candidate.empty()){++d_rejected;continue;}
          auto key=candidate;std::sort(key.begin(),key.end());
          if(key.size()==1)key[0]=std::abs(key[0]);
          if(!seen.insert(key).second){++d_rejected;continue;}
          d_candidates.push_back(std::move(candidate));
          attributionEvent(ac::Event::CANDIDATE_ACCEPTED,int(d_candidates.size()-1));
          if(d_candidates.size()==candidateBudget.limit)break;
        }
        ::cvc5::internal::prop::steer::candidatebudget::report(candidateBudget,d_candidates.size(),"minisat_cdclt");
        msapi::emitEvent("[steersmt-minisat] ASYNC_RESULT helper_reaped=1 request_conflicts="
            +std::to_string(d_requestConflicts)+" current_conflicts="+std::to_string(d_solver.conflicts));
        d_request.reset();d_finished=true;
        if(d_candidates.empty()){metrics("no_accepted_candidate");return false;}
        // Parent and unguided keep this exact native call stack and trail.
        // Only a guided child returns true and takes the controlled unwind.
        return forkAtCleanPoll();
      }
    }
    auto gate=sample(t,safe,"after_propagate");
    const bool control=msapi::timeOnlyControlEnabled();
    std::string legacyReason;bool legacyEligible=false;
    if(control){legacyReason=gate.reason;legacyEligible=gate.eligible;gate.eligible=msapi::timeOnlyControlClockReached(t);gate.reason="time_only_control";}
    if(msapi::timeoutRiskConfigured()){gate.eligible=msapi::timeoutRiskDue(t);gate.reason="whole_query_timeout_risk";}
    if((!msapi::asyncEnabled()&&!control)||d_request||d_finished||msapi::requestClaimed()||!safe
       ||(control&&!msapi::asyncEnabled()&&msapi::timeOnlyControlShadowRecorded()))return false;
    const bool forced=!msapi::timeoutRiskConfigured()&&!control&&msapi::offlineStub()&&!std::strcmp(env("CVC5_STEER_STUB_FORCE_GATE"),"1");
    if(!gate.eligible&&!forced)return false;
    if(control&&!msapi::timeOnlyControlPoolAttempt(t,safe,"minisat_cdclt",&d_solver,d_epoch,d_generation))return false;
    if(msapi::timeoutRiskConfigured()&&!msapi::timeoutRiskPoolAttempt(t,safe,"minisat_cdclt",&d_solver,d_epoch,d_generation))return false;
    if(msapi::effectiveRemainingSeconds()<msapi::stallConfig().request_timeout_s+msapi::stallConfig().min_branch_budget_s)return false;
    if(!msapi::queryCallFloorAllows(t))return false;
    z3llm::SolverSnapshot snapshot;
    snapshot.logic=d_proxy.steerLogic();snapshot.nativeCountersAvailable=true;
    snapshot.nativeRestartCountAvailable=false;snapshot.nativeClauseCountAvailable=false;
    snapshot.totalConflicts=d_solver.conflicts;snapshot.totalDecisions=d_solver.decisions;
    snapshot.nativeDecisionDepth=d_solver.decisionLevel();snapshot.numVars=d_solver.nVars();
    snapshot.elapsedSeconds=elapsed(t);snapshot.effectiveRemainingSeconds=msapi::effectiveRemainingSeconds();
    snapshot.guidanceGateReason=forced?"offline_forced":gate.reason;
    SnapshotBudgetTrace snapshotTrace;
    snapshotTrace.enabled=msapi::offlineStub()
        &&!std::strcmp(env("CVC5_STEER_API0_DIAGNOSTIC"),"1");
    snapshotTrace.nativeVars=d_solver.nVars();
    snapshotBudgetEvent(snapshotTrace,"pool","begin",snapshot);
    d_allowed.clear();d_nodes.clear();
    ::steersmt::focus::Selection focusSelection;
    if(msapi::focusSnapshotEnabled()) {
      std::vector<::steersmt::focus::Variable> pool;
      for(int v=0;v<d_solver.nVars();++v) {
        if(snapshotTrace.enabled)++snapshotTrace.scanned;
        if(!validAtom(v))continue;
        if(snapshotTrace.enabled)++snapshotTrace.validAtoms;
        const auto value=d_solver.value(v);
        const bool assigned=value!=Minisat::lbool(uint8_t(2));
        const double score=v<d_solver.activity.size()?d_solver.activity[v]
            :std::numeric_limits<double>::quiet_NaN();
        pool.push_back({v,score,assigned,value==Minisat::lbool(uint8_t(0))});
      }
      focusSelection=::steersmt::focus::select(std::move(pool),[&](int v,std::string& text) {
        const Node node=d_proxy.steerMappedNode(SatLiteral(v));
        if(snapshotTrace.enabled)++snapshotTrace.renderAttempts;
        try{text=msapi::parse(node.toString()).str();}catch(...){return false;}
        return true;
      });
      for(const auto& atom:focusSelection.atoms) {
        if(!d_allowed.emplace(atom.text,atom.variable+1).second)continue;
        d_nodes.emplace(atom.variable+1,d_proxy.steerMappedNode(SatLiteral(atom.variable)));
        if(atom.assigned)snapshot.currentAssignment.emplace_back(atom.text,atom.value);
        else snapshot.unassignedAtoms.push_back(atom.text);
        if(std::isfinite(atom.activity))snapshot.vsidsTopK.emplace_back(atom.text,atom.activity);
      }
    } else {
    for(int v=0;v<d_solver.nVars();++v)
    {
      // Selection order and deduplication are unchanged. A full category can
      // never insert another atom, so do not render its remaining variables.
      if(snapshot.currentAssignment.size()>=30&&snapshot.unassignedAtoms.size()>=50)break;
      if(snapshotTrace.enabled)++snapshotTrace.scanned;
      if(!validAtom(v))continue;
      if(snapshotTrace.enabled)++snapshotTrace.validAtoms;
      const auto value=d_solver.value(v);const bool assigned=value!=Minisat::lbool(uint8_t(2));
      if((assigned&&snapshot.currentAssignment.size()>=30)||(!assigned&&snapshot.unassignedAtoms.size()>=50))continue;
      const Node node=d_proxy.steerMappedNode(SatLiteral(v));
      if(snapshotTrace.enabled)++snapshotTrace.renderAttempts;
      std::string text;try{text=msapi::parse(node.toString()).str();}catch(...){continue;}
      if(text.size()>2000)continue;
      if(!d_allowed.emplace(text,v+1).second)continue;
      d_nodes.emplace(v+1,node);
      if(assigned)snapshot.currentAssignment.emplace_back(text,value==Minisat::lbool(uint8_t(0)));
      else snapshot.unassignedAtoms.push_back(text);
    }
    }
    snapshotBudgetEvent(snapshotTrace,"pool","end",snapshot);
    if(d_allowed.empty())return false;
    snapshot.numTheoryAtoms=d_allowed.size();
    const std::string& formula=d_proxy.steerInputFormula();
    snapshot.formulaSummary=formula;
    if(control&&!msapi::recordTimeOnlyControlReady(now(),safe,d_allowed.size(),"minisat_cdclt",&d_solver,d_epoch,d_generation,snapshot.logic.c_str(),legacyReason.c_str(),legacyEligible))return false;
    if(!msapi::asyncEnabled())return false;
    if(msapi::timeoutRiskConfigured()&&!msapi::recordTimeoutRiskReady(now(),safe,d_allowed.size(),"minisat_cdclt",&d_solver,d_epoch,d_generation))return false;
    if(!msapi::tryClaimRequest())return false;
    const bool contextRequested=::steersmt::native_context::parse(std::getenv("CVC5_STEER_NATIVE_CONTEXT")).enabled;
    snapshotBudgetEvent(snapshotTrace,"context","begin",snapshot,contextRequested);
    if(contextRequested)collectNativeContext(snapshot);
    snapshotBudgetEvent(snapshotTrace,"context","end",snapshot,contextRequested);
    if(msapi::focusSnapshotEnabled())
      msapi::reportFocusSnapshotProvenance(focusSelection.selected_finite_activity>0,
          focusSelection.invalid_activity==0,focusSelection.eligible_variable_pool,
          focusSelection.rendered_candidates_seen,focusSelection.assigned,focusSelection.unassigned,
          focusSelection.invalid_activity,focusSelection.selected_finite_activity);
    d_request.reset(new ::steersmt::AsyncForkRequest());d_started=now();
    d_requestEpoch=d_epoch;d_requestGeneration=d_generation;d_requestConflicts=d_solver.conflicts;
    snapshotBudgetEvent(snapshotTrace,"request","begin",snapshot,contextRequested);
    const bool requestStarted=msapi::startClaimedRequest(*d_request,snapshot,formula,d_allowed.begin()->first);
    snapshotBudgetEvent(snapshotTrace,"request","end",snapshot,contextRequested,
                        requestStarted?1:0,d_request->helperPid());
    if(!requestStarted)
    {d_response.apiError=true;finishRequest("helper_start_failed");return false;}
    d_attributionHelperPid=d_request->helperPid();
    attributionEvent(ac::Event::HELPER_SPAWN);
    d_startedRequest=true;
    msapi::emitEvent("[steersmt-minisat] GATE kind="+std::string(control?"time_only_control":(gate.reason=="sparse_nia_low_conflicts_high_decisions_v1"?"sparse_nia_low_conflicts_high_decisions_v1":(gate.reason=="sparse_lia_aggregate_v2"?"sparse_lia_aggregate_v2":(gate.reason=="lra_coarse_actual_endpoints_v23"?"lra_coarse_actual_endpoints_v23":"dynamic_stall"))))
        +" elapsed="+std::to_string(elapsed(t))+" atoms="+std::to_string(d_allowed.size())
        +" forced_offline="+(forced?"1":"0"));
    msapi::emitEvent("[steersmt-minisat] ASYNC_REQUEST helper_pid="+std::to_string(d_request->helperPid())
        +" native_continues=1 one_global_claim=1");
    metrics(msapi::offlineStub()?"offline_request_pending":"api_in_progress");
    return false;
  }
  void nativeReturnedImpl(bool controlled)
  {
    sample(now(),false,"native_solve_end",true);
    if(!controlled && d_request)finishRequest("native_finished_response_discarded");
    if(!controlled)msapi::invalidateSparseLiaHistory("minisat_native_solve_end");
  }
  // Guided assignments and unguided proof imports commit here. Never fork here.
  void commitAtWrapperBoundaryImpl()
  {
    // This is the same existing controlled UNKNOWN/unwind boundary. An
    // unguided receiver is not a preassigned guided branch, so handle it first.
    if(d_handoff.pending()) {
      const bool clean=!d_solver.minisat_busy&&d_solver.decisionLevel()==0
          &&d_solver.getAssertionLevel()==0&&!d_solver.lemmas.size()
          &&!d_solver.asynch_interrupt
          &&msapi::effectiveRemainingSeconds()>=::steersmt::lateverifiedimport::minimumRemainingSeconds(msapi::stallConfig().min_branch_budget_s);
      const auto imported=d_handoff.commit(&d_solver,clean,
          [this](int variable){return handoffAtomId(variable);},
          [this](const std::vector<int>& literals) {
            SatClause clause;for(int literal:literals)clause.push_back(toLiteral(literal));
            d_wrapper.addClause(clause,false);
          },[](const std::string& event){msapi::emitEvent(event);},[](){return now();});
      if(imported && secondLemmaRestartEnabled()) {
        msapi::emitEvent("[steersmt-minisat] HANDOFF_RESTART ordinal="
            +std::to_string(d_handoff.restartOrdinal())+" proof_count="+std::to_string(imported)
            +" monotonic_ns="+std::to_string(now()));
      }
      return;
    }
    if(!d_commit || !d_guided || d_split.empty())branchUnknown("missing_guided_assignment");
    if(::steersmt::jointcover::enabled()) {
      namespace jc=::steersmt::jointcover;const auto& state=jc::childAssignment();
      if(!state.active||!state.plan.valid||state.plan.scope.backend!=jc::Backend::MiniSat
         ||state.plan.scope.context!=reinterpret_cast<uintptr_t>(&d_solver)
         ||(state.branch.role!=jc::Role::JointPositive&&state.branch.role!=jc::Role::Negative)
         ||d_negative!=(state.branch.role==jc::Role::Negative))
        branchUnknown("missing_or_mismatched_joint_assignment");
    }
    d_commit=false;d_finished=true;
    if(d_solver.minisat_busy||d_solver.decisionLevel()!=0||d_solver.lemmas.size()
       ||d_solver.asynch_interrupt||msapi::effectiveRemainingSeconds()<msapi::stallConfig().min_branch_budget_s)
      branchUnknown("invalid_or_expired_guided_wrapper_boundary");
    for(int literal:d_split)
    {
      const int v=std::abs(literal)-1;
      if(!validAtom(v)||d_proxy.steerMappedNode(SatLiteral(v))!=d_nodes.at(v+1))
        branchUnknown("stale_atom_at_guided_wrapper_boundary");
    }
    if(msapi::offlineStub()&&!std::strcmp(env("CVC5_STEER_STUB_COMMIT_REJECT"),"1"))
      branchUnknown("offline_guided_commit_rejected");
    msapi::emitEvent("[steersmt-minisat] SAFE_BOUNDARY native_unknown=1 busy=0 level=0 assumptions_reapply=1 assigned_side_only=1");
    try {
      if(::steersmt::jointcover::enabled()&&::steersmt::jointcover::childAssignment().active
          &&::steersmt::jointcover::childAssignment().branch.role==::steersmt::jointcover::Role::JointPositive) {
        const auto& jointState=::steersmt::jointcover::childAssignment();
        for(size_t c=0;c<jointState.plan.clause_count;++c) {
          SatClause clause;for(size_t i=0;i<jointState.plan.clauses[c].size;++i)
            clause.push_back(toLiteral(jointState.plan.clauses[c].literals[i]));
          d_wrapper.addClause(clause,false);
        }
      } else {
      if(!d_negative){SatClause clause;for(int lit:d_split)clause.push_back(toLiteral(lit));d_wrapper.addClause(clause,false);}
      else for(int lit:d_split){SatClause unit{~toLiteral(lit)};d_wrapper.addClause(unit,false);}
      }
    } catch(...) {branchUnknown("guided_permanent_clause_exception");}
    if(::steersmt::jointcover::enabled()&&::steersmt::jointcover::childAssignment().active) {
      auto& state=::steersmt::jointcover::childAssignment();state.installed=true;
      ::steersmt::jointcover::emitBranch(state.plan,state.branch,true);
    }
    d_splitInstalled=true;
  }
  bool forkAtCleanPoll()
  {
    if(!locallyClean() || msapi::effectiveRemainingSeconds()<msapi::stallConfig().min_branch_budget_s)
      {metrics("expired_clean_poll_parent_resume");return false;}
    // Keep SIGCHLD handlers from stealing wait ownership while coordinating.
    // Automatic kernel reaping is separately rejected before every fork.
    ChildSignalMask mask;
    if(!mask.valid || !forkSafe()){metrics("fork_process_contract_rejected");return false;}
    // V31 opt-in complete cover; the legacy pair path below remains default.
    namespace jc=::steersmt::jointcover;
    const bool joint=jc::enabled();
    namespace gb=::steersmt::guided_budget;
    const auto cap=joint?gb::Limit{}:gb::Limit::configured();
    jc::Plan jointPlan;
    if(joint) {
      const auto stage=msapi::stageBudgetSnapshot();
      jointPlan=jc::makePlan(d_candidates,jc::Scope{uint64_t(getpid()),
        reinterpret_cast<uintptr_t>(&d_solver),d_epoch,d_generation,
        stage.strategy_id,jc::Backend::MiniSat});
      if(!jointPlan.valid){metrics("invalid_joint_cover_plan_parent_resume");return false;}
      jc::emitPlan(jointPlan,"minisat_cdclt");
    }
    jc::Ledger jointLedger(jointPlan);
    lh::ForkPair handoffPair(!joint,&d_solver,d_candidates,
        [this](int variable){return handoffAtomId(variable);});
    const auto before=searchFingerprint();
    msapi::emitEvent("[steersmt-minisat] PREFORK_SEARCH pid="+std::to_string(getpid())+" context="+std::to_string(reinterpret_cast<uintptr_t>(&d_solver))+" epoch="+std::to_string(d_epoch)+" generation="+std::to_string(d_generation)+" state="+before);
    msapi::emitAcceptedCandidates(d_candidates,d_allowed,"minisat_cdclt");
    std::cout.flush();std::cerr.flush();fflush(nullptr);
    std::vector<Child> children;
    // Allocate all ownership slots before fork; registration must not allocate.
    children.reserve(7);
    static_assert(std::is_nothrow_move_constructible<Child>::value);
    static_assert(std::is_nothrow_default_constructible<std::string>::value);
    ChildrenOwner childrenOwner{children,getpid()};
    attributionEvent(ac::Event::PREFORK);
    for(int branch=-1;branch<(joint?int(jointPlan.clause_count+1):int(2*d_candidates.size()));++branch)
    {
      if(!forkSafe() || msapi::effectiveRemainingSeconds()<msapi::stallConfig().min_branch_budget_s)break;
      const auto jointBranch=joint?jointPlan.branch(size_t(branch+1)):jc::Branch{};
      const int candidateId=joint?jointBranch.candidate:(branch<0?-1:branch/2);
      const bool negative=joint?jointBranch.role==jc::Role::Negative:(branch>=0&&branch%2==1);
      FILE* tmp=tmpfile();if(!tmp){if(branch<0)break;continue;}
      int fd=dup(fileno(tmp));fclose(tmp);if(fd<0){if(branch<0)break;continue;}
      auto handoffAuthority=handoffPair.authorityFor(candidateId);
      const auto parent=getpid();
      const auto verifyWindow=cap.start(candidateId>=0);
      const auto pid=fork();
      if(pid==0)
      {
        if(prctl(PR_SET_PDEATHSIG,SIGKILL)!=0||getppid()!=parent)_exit(1);
        d_childSetupInProgress=true;
        for(auto& child:children){if(child.fd>=0)close(child.fd);child.fd=-1;child.authority.reset();}
        children.clear();
        handoffPair.adoptChild(candidateId,negative,handoffAuthority);
        if(dup2(fd,STDOUT_FILENO)<0)_exit(1);close(fd);
        const bool guided=branch>=0;
        if(guided)
        {
          d_guided=true;msapi::markGuidedChild();d_negative=negative;
          if(joint) {
            if(!jc::activate(jointPlan,jointBranch))branchUnknown("invalid_joint_branch_assignment");
            d_split.clear();
            if(jointBranch.role==jc::Role::JointPositive) {
              for(size_t c=0;c<jointPlan.clause_count;++c)
                for(size_t i=0;i<jointPlan.clauses[c].size;++i)d_split.push_back(jointPlan.clauses[c].literals[i]);
            } else d_split=d_candidates[size_t(candidateId)];
          } else d_split=d_candidates[branch/2];
          d_commit=true;
        }
        msapi::emitEvent("[steersmt-minisat] FORK candidate="+std::to_string(joint?candidateId:(branch<0?-1:branch/2))
            +" side="+(joint?std::string(jc::roleName(jointBranch.role)):(branch<0?std::string("unguided"):branch%2?"negative":"positive"))
            +" fork_before_unwind=1 permanent_wrapper_add_pending="+(guided?"1":"0")
            +" original_search_preserved="+(guided?"0":"1"));
        if(joint)jc::emitBranch(jointPlan,jointBranch,false);
        if(msapi::offlineStub())
        {
          if(!std::strcmp(env("CVC5_STEER_STUB_ALL_UNKNOWN"),"1")){std::cout<<"unknown"<<std::endl;_exit(1);}
          const char* key=branch<0?"CVC5_STEER_STUB_UNGUIDED_DELAY_MS":(joint?negative:bool(branch%2))?"CVC5_STEER_STUB_NEGATIVE_DELAY_MS":"CVC5_STEER_STUB_POSITIVE_DELAY_MS";
          const auto delay=std::strtoul(env(key,"0"),nullptr,10);
          std::this_thread::sleep_for(std::chrono::milliseconds(std::min(5000UL,delay)));
        }
        if(!guided){verifyPreservedSearch(before,"unguided_resume");d_childSetupInProgress=false;return false;}
        msapi::emitEvent("[steersmt-minisat] CONTROLLED_UNWIND guided_only=1 native_mutation=0 final_sat_cache_reused=0");
        return true;
      }
      if(branch<0)handoffPair.parentAfterUnguidedFork(pid);
      if(pid<0){close(fd);if(branch<0)break;continue;}
      if(handoffAuthority)handoffAuthority->adoptCoordinator(pid);
      children.push_back({pid,fd,candidateId,negative,false,{},
                          std::move(handoffAuthority),verifyWindow});
      attributionEvent(ac::Event::BRANCH_START,candidateId,negative,pid);
    }
    // Unguided is mandatory and is always the first successfully forked child.
    if(children.empty()){verifyPreservedSearch(before,"fork_failed_parent_resume");metrics("fork_failed_parent_resume");return false;}
    while(true)
    {
      lh::ForkPair::ProofBatch handoffProofs{};
      size_t pending=0;std::string verdict,winner;
      for(auto& child:children)
      {
        if(child.done)continue;
        int status=0;const auto found=waitpid(child.pid,&status,WNOHANG);
        if(!found||(found<0&&errno==EINTR)) {
          // Only this sole reaper sees WNOHANG==0 for this owned child.
          // Keep it pending so the original loop receives its real status.
          if(found==0&&child.verifyWindow.requestCancellationAfterPoll(found)) {
            ac::PreserveErrno preserve;
            const int result=::kill(child.pid,SIGKILL);
            const int signalError=result==0?0:errno;
            noteVerificationCancellation(child,result,signalError);
          }
          ++pending;continue;
        }
        child.done=true;
        if(found>0&&WIFEXITED(status))
        {
          const auto answer=readVerdict(child.fd);
          if(WEXITSTATUS(status)==0)child.verdict=answer;
          else if(WEXITSTATUS(status)==1&&answer=="unknown")child.verdict="unknown";
        }
        attributionEvent(ac::Event::BRANCH_RESULT,child.candidate,child.negative,child.pid,child.verdict,found>0?status:-1);
        msapi::emitEvent("[steersmt-minisat] BRANCH_RESULT candidate="+std::to_string(child.candidate)
          +" negative="+(child.negative?"1":"0")+" verdict="+(child.verdict.empty()?"error":child.verdict)
          +" wait_status="+(found>0?std::to_string(status):"unavailable"));
        lh::ForkPair::confirm(handoffProofs,child.authority,child.candidate,
            child.negative,found,status,child.verdict);
        if(joint) {
          const auto slot=jointPlan.slot(child.candidate,child.negative);
          (void)jointLedger.record(slot,jointPlan,jc::parseVerdict(child.verdict.c_str()),
            found>0&&WIFEXITED(status)&&WEXITSTATUS(status)==0);
          const auto reduced=jointLedger.reduce();
          if(reduced!=jc::Verdict::Unknown){verdict=reduced==jc::Verdict::Sat?"sat":"unsat";
            winner=reduced==jc::Verdict::Sat?(child.candidate==-1?"unguided_sat":child.candidate==-2?"joint_positive_sat":"joint_negative_sat_candidate_"+std::to_string(child.candidate))
              :(jointLedger.results[0]==jc::Verdict::Unsat?"unguided_unsat":"joint_cover_complete_unsat");break;}
        } else {
        if(child.verdict=="sat"){verdict="sat";winner=child.candidate<0?"unguided_sat":child.negative?"negative_sat":"positive_sat";break;}
        if(child.verdict=="unsat"&&child.candidate<0){verdict="unsat";winner="unguided_unsat";break;}
        }
      }
      if(!joint&&verdict.empty())for(size_t candidate=0;candidate<d_candidates.size();++candidate)
      {
        bool pos=false,neg=false;
        for(const auto& child:children)if(child.candidate==int(candidate)&&child.verdict=="unsat")
          {if(child.negative)neg=true;else pos=true;}
        if(pos&&neg){verdict="unsat";winner="paired_unsat_candidate_"+std::to_string(candidate);break;}
      }
      if(joint&&!verdict.empty())jc::emitReduction(jointLedger,jointLedger.reduce());
      if(!verdict.empty()){cleanup(children);metrics(winner);std::cout<<verdict<<std::endl;_exit(0);}
      if(!pending||msapi::effectiveRemainingSeconds()<=0)
      {cleanup(children);verifyPreservedSearch(before,"parent_resume");metrics("all_inconclusive_original_parent_resume");return false;}
      handoffPair.send(handoffProofs,
          [](const std::string& event){msapi::emitEvent(event);},[](){return now();});
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  void noteBacktrack(int level)
  {
    if(d_guided&&d_splitInstalled&&!d_guidedBacktrackLogged&&msapi::offlineStub()){
      d_guidedBacktrackLogged=true;
      msapi::emitEvent("[steersmt-minisat] OFFLINE_GUIDED_BACKTRACK level="+std::to_string(level)+" permanent_wrapper_clauses_retained=1");
    }
  }
  bool validateNativeSat()
  {
    bool handoffModel=false;
    try {
      handoffModel=lh::satSatisfies(&d_solver,[this](int literal) {
        const int v=std::abs(literal)-1;
        if(v<0||v>=d_solver.model.size())return false;
        return d_solver.modelValue(MinisatSatSolver::toMinisatLit(toLiteral(literal)))
            ==Minisat::lbool(uint8_t(0));
      });
    }catch(...){handoffModel=false;}
    if(!handoffModel){msapi::emitEvent("[steersmt-minisat] HANDOFF_MODEL_CHECK result=rejected_unknown");return false;}
    if(!d_guided)return true;
    if(!d_splitInstalled)return false;
    bool result=false;
    try {
      if(msapi::offlineStub()&&!std::strcmp(env("CVC5_STEER_STUB_MODEL_FAULT"),"exception"))
        throw std::runtime_error("offline_model_exception");
      if(msapi::offlineStub()&&!std::strcmp(env("CVC5_STEER_STUB_MODEL_FAULT"),"missing"))
        throw std::runtime_error("offline_model_missing");
      if(::steersmt::jointcover::enabled()) {
        namespace jc=::steersmt::jointcover;const auto& state=jc::childAssignment();
        result=state.active&&state.installed&&state.plan.scope.context==reinterpret_cast<uintptr_t>(&d_solver)
          &&state.plan.scope.backend==jc::Backend::MiniSat
          &&jc::modelSatisfies(state.plan,state.branch,[&](int literal) {
            const int v=std::abs(literal)-1;
            if(v<0||v>=d_solver.model.size())return jc::Truth::Unknown;
            const auto value=d_solver.modelValue(MinisatSatSolver::toMinisatLit(toLiteral(literal)));
            return value==Minisat::lbool(uint8_t(0))?jc::Truth::True:
              value==Minisat::lbool(uint8_t(1))?jc::Truth::False:jc::Truth::Unknown;
          });
        jc::emitModelCheck(state,result);
      } else {
      if(d_negative)result=true;
      for(int literal:d_split) {
        const int v=std::abs(literal)-1;
        if(v<0||v>=d_solver.model.size()){result=false;break;}
        const auto value=d_solver.modelValue(MinisatSatSolver::toMinisatLit(toLiteral(literal)));
        if(d_negative){if(value!=Minisat::lbool(uint8_t(1))){result=false;break;}}
        else if(value==Minisat::lbool(uint8_t(0)))result=true;
      }
      }
    } catch(...){result=false;}
    msapi::emitEvent(std::string("[steersmt-minisat] SPLIT_MODEL_CHECK result=")+(result?"true":"rejected_unknown"));
    return result;
  }

 private:
  static bool secondLemmaRestartEnabled() noexcept
  {
    static const bool enabled=
        std::strcmp(env("CVC5_STEER_MINISAT_SECOND_LEMMA_RESTART","0"),"1")==0;
    return enabled;
  }

  pid_t d_attributionHelperPid=-1;
  void attributionEvent(ac::Event event, int candidate=-1, bool negative=false,
                        pid_t branchPid=-1, std::string_view verdict={}, int waitStatus=-1) const noexcept {
    ac::Side side=ac::Side::Unknown;
    ac::Verdict outcome=ac::Verdict::Unknown;
    if(event==ac::Event::BRANCH_START||event==ac::Event::BRANCH_RESULT) {
      side=candidate==-1?ac::Side::Unguided:candidate<0?ac::Side::Unknown
          :negative?ac::Side::Negative:ac::Side::Positive;
      if(event==ac::Event::BRANCH_RESULT)
        outcome=verdict=="sat"?ac::Verdict::Sat:verdict=="unsat"?ac::Verdict::Unsat
            :verdict=="unknown"?ac::Verdict::Unknown:ac::Verdict::Error;
    }
    ac::emit(event,ac::Backend::MiniSat,msapi::queryStartNs(),getpid(),d_attributionHelperPid,
             candidate,side,branchPid,outcome,waitStatus,msapi::telemetryFd());
  }
  struct Child {pid_t pid;int fd,candidate;bool negative,done;std::string verdict;
    std::optional<lh::GuidedProofAuthority> authority;
    ::steersmt::guided_budget::Window verifyWindow;};
  void noteVerificationCancellation(const Child& child,int result,int signalError)const noexcept
  {
    const int fd=msapi::telemetryFd();
    struct stat status{};
    if(fd<0||::fstat(fd,&status)!=0||!S_ISREG(status.st_mode))return;
    ac::Buffer record;
    record.literal("[steersmt-guided-verify] backend=minisat_cdclt event=cancel query_start_ns=");
    record.number(msapi::queryStartNs());
    record.literal(" monotonic_observed_ns=");record.number(now());
    record.literal(" owner_pid=");record.number(uint64_t(getpid()));
    record.literal(" helper_pid=");record.signedNumber(d_attributionHelperPid);
    record.literal(" candidate=");record.signedNumber(child.candidate);
    record.literal(" negative=");record.number(child.negative?1:0);
    record.literal(" branch_pid=");record.number(uint64_t(child.pid));
    record.literal(" signal_result=");record.signedNumber(result);
    record.literal(" signal_errno=");record.signedNumber(signalError);
    record.literal("\n");
    if(record.valid)(void)::write(fd,record.bytes,record.size);
  }
  lh::RestartHandoff d_handoff;
  std::optional<uint64_t> handoffAtomId(int variable)const {
    const int v=variable-1;
    if(variable<=0||v>=d_solver.nVars()||!d_solver.theory[v]
       ||d_solver.steerIsEliminated(v))return std::nullopt;
    const auto node=d_proxy.steerMappedNode(SatLiteral(v));
    if(node.isNull())return std::nullopt;
    return node.getId();
  }
  struct SnapshotBudgetTrace {
    bool enabled=false;
    int nativeVars=0;
    uint64_t scanned=0,validAtoms=0,renderAttempts=0;
  };
  // Explicit API0-only observation. Every event gets a new monotonic timestamp;
  // none uses the earlier GATE sample time or changes the authoritative t0.
  void snapshotBudgetEvent(const SnapshotBudgetTrace& trace,const char* phase,
                           const char* boundary,const z3llm::SolverSnapshot& snapshot,
                           bool contextRequested=false,int startOk=-1,pid_t helperPid=-1)const
  {
    if(!trace.enabled)return;
    const uint64_t timestamp=now(),queryStart=msapi::queryStartNs();
    const auto budget=msapi::stageBudgetSnapshot();
    nlohmann::json event={{"schema_version","minisat_snapshot_budget_api0_v1"},
      {"api0_diagnostic",true},{"offline_stub",true},{"pid",getpid()},
      {"context",reinterpret_cast<uintptr_t>(&d_solver)},
      {"epoch",d_epoch},{"identity_generation",d_generation},
      {"phase",phase},{"boundary",boundary},{"monotonic_ns",timestamp},
      {"query_start_ns",queryStart},{"nVars",trace.nativeVars},
      {"scanned_variables",trace.scanned},{"valid_atoms_visited",trace.validAtoms},
      {"render_attempts",trace.renderAttempts},
      {"selected_assigned",snapshot.currentAssignment.size()},
      {"selected_unassigned",snapshot.unassignedAtoms.size()},
      {"focus_enabled",msapi::focusSnapshotEnabled()},
      {"context_requested",contextRequested},
      {"global_remaining_s",budget.global_remaining_s},
      {"effective_remaining_s",budget.effective_remaining_s},
      {"stage_kind",budget.stage_kind},{"strategy_id",budget.strategy_id}};
    event["query_elapsed_ns"]=queryStart&&timestamp>=queryStart
        ?nlohmann::json(timestamp-queryStart):nlohmann::json(nullptr);
    event["stage_remaining_s"]=budget.stage_remaining_s
        ?nlohmann::json(*budget.stage_remaining_s):nlohmann::json(nullptr);
    if(startOk>=0){event["start_ok"]=bool(startOk);event["helper_pid"]=helperPid;}
    msapi::emitEvent("[steersmt-snapshot-budget] "+event.dump());
  }
  static const char* env(const char* k,const char* def=""){const auto* v=std::getenv(k);return v?v:def;}
  static std::string inputLogic(){const auto* value=env("CVC5_STEER_INPUT_LOGIC","missing");for(const auto* allowed:{"QF_LIA","QF_LRA","QF_NIA","QF_BV","missing"})if(!std::strcmp(value,allowed))return value;return "invalid";}
  static uint64_t now(){return ::steersmt::AsyncForkRequest::nowNs();}
  static SatLiteral toLiteral(int lit){return SatLiteral(std::abs(lit)-1,lit<0);}
  static std::string readVerdict(int fd)
  {std::string all;char buf[4096];off_t off=0;while(all.size()<1048576){auto n=pread(fd,buf,sizeof(buf),off);if(n<=0)break;all.append(buf,n);off+=n;}if(all.size()>=1048576)return {};std::istringstream in(all);std::string line,out;unsigned count=0;while(std::getline(in,line))if(line=="sat"||line=="unsat"||line=="unknown"){out=line;++count;}return count==1?out:std::string();}
  struct ChildSignalMask {
    sigset_t oldmask{};bool valid=false;
    ChildSignalMask(){sigset_t block;sigemptyset(&block);sigaddset(&block,SIGCHLD);valid=sigprocmask(SIG_BLOCK,&block,&oldmask)==0;}
    ~ChildSignalMask(){if(valid)sigprocmask(SIG_SETMASK,&oldmask,nullptr);}
  };
  struct ChildrenOwner {
    std::vector<Child>& children;pid_t owner;
    ~ChildrenOwner(){if(getpid()==owner)cleanup(children);}
  };
  template<class Action> void guardObservation(Action action) {
    if(d_disabled)return;
    try {action();}
    catch(...) {
      d_disabled=true;d_request.reset();
      const char message[]="[steersmt-minisat] FRONTEND_EXCEPTION disabled=1 native_propagation_exception_not_caught=1\n";
      (void)write(msapi::telemetryFd(),message,sizeof(message)-1);
      if(d_guided||d_childSetupInProgress){const char answer[]="unknown\n";(void)write(STDOUT_FILENO,answer,sizeof(answer)-1);_exit(1);}
    }
  }
  static bool forkSafe() {
    struct sigaction action{};
    if(sigaction(SIGCHLD,nullptr,&action)!=0||action.sa_handler==SIG_IGN||(action.sa_flags&SA_NOCLDWAIT))return false;
    DIR* directory=opendir("/proc/self/task");if(!directory)return false;
    unsigned count=0;while(auto* entry=readdir(directory))if(entry->d_name[0]!='.')++count;
    closedir(directory);return count==1;
  }
  static void cleanup(std::vector<Child>& children)
  {
    for(auto& child:children) {
      if(!child.done) {
        int status=0;pid_t found;
        do {found=waitpid(child.pid,&status,WNOHANG);}while(found<0&&errno==EINTR);
        if(found==0){kill(child.pid,SIGKILL);while(waitpid(child.pid,&status,0)<0&&errno==EINTR){}}
        child.done=true;
      }
      if(child.fd>=0){close(child.fd);child.fd=-1;}
    }
  }
  [[noreturn]] void branchUnknown(const char* reason) {
    const char prefix[]="[steersmt-minisat] GUIDED_REJECT reason=";
    const char suffix[]=" unconstrained_resume=0\n";
    (void)write(msapi::telemetryFd(),prefix,sizeof(prefix)-1);
    (void)write(msapi::telemetryFd(),reason,std::strlen(reason));
    (void)write(msapi::telemetryFd(),suffix,sizeof(suffix)-1);
    const char answer[]="unknown\n";(void)write(STDOUT_FILENO,answer,sizeof(answer)-1);_exit(1);
  }
  std::string searchFingerprint()const {
    uint64_t hash=1469598103934665603ULL;
    for(int i=0;i<d_solver.trail.size();++i){const auto lit=d_solver.trail[i];hash^=uint64_t(Minisat::var(lit))*2+Minisat::sign(lit);hash*=1099511628211ULL;}
    nlohmann::json j={{"trail_hash",hash},{"trail_size",d_solver.trail.size()},
      {"decision_level",d_solver.decisionLevel()},{"qhead",d_solver.qhead},
      {"conflicts",d_solver.conflicts},{"decisions",d_solver.decisions},{"propagations",d_solver.propagations},
      {"starts",d_solver.starts},{"strategy_id",msapi::stageBudgetSnapshot().strategy_id},{"learnts",d_solver.nLearnts()},{"clauses",d_solver.nClauses()}};
    return j.dump();
  }
  void verifyPreservedSearch(const std::string& before,const char* where) {
    const auto after=searchFingerprint();
    const bool same=before==after;
    msapi::emitEvent(std::string("[steersmt-minisat] PRESERVED_SEARCH where=")+where+" equal="+(same?"1":"0")+" state="+after);
    if(!same)branchUnknown("unmodified_search_invariant_failed");
  }
  double elapsed(uint64_t t)const{return t>=msapi::queryStartNs()?(t-msapi::queryStartNs())/1e9:0;}
  void metrics(const std::string& reason){msapi::reportRequestMetrics(d_latency,d_response,"minisat_"+reason,msapi::offlineStub()?0:(d_startedRequest?1:0),d_rejected);}
  void finishRequest(const std::string& reason){metrics(reason);d_request.reset();d_finished=true;}
  bool locallyClean()const{return d_solver.conflicts>=0&&d_solver.decisions>=0&&d_solver.propagations>=0
    &&!d_solver.lemmas.size()&&d_solver.qhead>=d_solver.trail.size()&&!d_solver.recheck&&!d_solver.asynch_interrupt
    &&(d_solver.conflict_budget<0||d_solver.conflicts<d_solver.conflict_budget)
    &&(d_solver.propagation_budget<0||d_solver.propagations<d_solver.propagation_budget);}
  bool validAtom(int v)const
  {return v>=0&&v<d_solver.nVars()&&d_solver.theory[v]&&d_solver.decision[v]
    &&!d_solver.steerIsEliminated(v)&&!d_proxy.steerMappedNode(SatLiteral(v)).isNull()
    &&!(d_solver.value(v)!=Minisat::lbool(uint8_t(2))&&d_solver.level(v)==0&&d_solver.user_level(v)==0&&d_solver.intro_level(v)==0);}
  // Request-only observation: no native mutation, lazy explanation, new SAT
  // variable, retained Node, or additional allowed candidate atom.
  void collectNativeContext(z3llm::SolverSnapshot& snapshot)const
  {
    // Explicit request-only experiment. Default and malformed settings execute
    // the exact existing collector below, without experimental counters/logging.
    if(::steersmt::cached_snapshot_clauses::enabled(std::getenv(
          ::steersmt::cached_snapshot_clauses::environment))) {
      collectNativeContextCached(snapshot);return;
    }
    namespace nc = ::steersmt::native_context;
    auto& context=snapshot.nativeContext;
    context.requested=true;context.backend=nc::Backend::MiniSatCdclt;
    context.atomMetadataAvailable=true;context.clauseContextAvailable=true;
    context.allowedAtomCount=d_allowed.size();
    context.clauseRefsScanned=0;context.literalReads=0;context.clauseTextBytes=0;
    context.incompleteClausesSkipped=0;context.oversizeClausesSkipped=0;
    std::array<Minisat::CRef,nc::maxAtoms> reasons{};size_t reasonCount=0;
    const auto appendAtom=[&](const std::string& text,nc::AtomList list,size_t index) {
      if(context.atoms.size()>=nc::maxAtoms)return;
      const auto allowed=d_allowed.find(text);
      if(allowed==d_allowed.end())return;
      const int v=allowed->second-1;
      if(v<0||v>=d_solver.nVars())return;
      nc::AtomMetadata metadata;
      metadata.list=list;metadata.index=index;metadata.nativeVariable=v;
      metadata.introScope=d_solver.intro_level(v);
      const auto value=d_solver.value(v);
      if(value==Minisat::lbool(uint8_t(2))) {
        // cancelUntil deliberately leaves old level/reason/user-level slots;
        // they are not current assignment metadata and must not be exported.
        metadata.reasonKind=nc::ReasonKind::Unassigned;
      } else {
        metadata.value=value==Minisat::lbool(uint8_t(0));
        const int level=d_solver.level(v);
        if(level>=0)metadata.decisionLevel=static_cast<uint64_t>(level);
        metadata.userScope=d_solver.user_level(v);
        const auto reason=d_solver.vardata[v].d_reason;
        if(reason==Minisat::CRef_Undef)metadata.reasonKind=nc::ReasonKind::DecisionOrUnit;
        else if(reason==Minisat::CRef_Lazy)metadata.reasonKind=nc::ReasonKind::LazyTheory;
        else {
          metadata.reasonKind=nc::ReasonKind::NativeClause;
          reasons[reasonCount++]=reason;
        }
      }
      if(v<d_solver.activity.size()&&std::isfinite(d_solver.activity[v]))
        metadata.activity=d_solver.activity[v];
      context.atoms.push_back(std::move(metadata));
    };
    for(size_t i=0;i<snapshot.currentAssignment.size();++i)
      appendAtom(snapshot.currentAssignment[i].first,nc::AtomList::Assigned,i);
    for(size_t i=0;i<snapshot.unassignedAtoms.size();++i)
      appendAtom(snapshot.unassignedAtoms[i],nc::AtomList::Unassigned,i);

    std::set<Minisat::CRef> visited;
    std::set<std::string> clauseTexts;
    // The existing printer can traverse a DAG before its first output byte.
    // Bound the actual unfolded term view before invoking it. Unknown kinds,
    // parameterized operators, skolems and new variable names are conservative
    // omissions, never shortened clauses. All storage is request-local/fixed.
    constexpr size_t maxTermNodes=1024,maxTermEdges=1024;
    constexpr size_t maxLiteralNodes=128,maxTermDepth=32,maxTermChildren=32;
    struct TermFrame { TNode node{};size_t depth=0; };
    size_t termNodes=0,termEdges=0;
    std::array<TNode,128> knownVariables;size_t knownVariableCount=0;
    std::array<TNode,256> knownSeen;size_t knownSeenCount=0;
    std::array<TermFrame,256> knownStack{};size_t knownPending=0;
    // A variable printed inside an already complete <=2000-byte allowed atom
    // has a bounded printed name. No getName() (which copies) is used to size
    // previously unseen names. Context-only variables not found here are out.
    for(const auto& selected:d_nodes) {
      if(termNodes>=256||termEdges>=512)break;
      knownStack[knownPending++]={selected.second,0};
      while(knownPending&&termNodes<256&&termEdges<512) {
        const auto frame=knownStack[--knownPending];++termNodes;
        bool seen=false;
        for(size_t i=0;i<knownSeenCount;++i)if(knownSeen[i]==frame.node){seen=true;break;}
        if(seen)continue;
        if(knownSeenCount==knownSeen.size())break;
        knownSeen[knownSeenCount++]=frame.node;
        if(frame.node.getKind()==Kind::VARIABLE) {
          if(knownVariableCount<knownVariables.size())knownVariables[knownVariableCount++]=frame.node;
          continue;
        }
        const size_t children=frame.node.getNumChildren();
        if(children>maxTermChildren||frame.depth>=maxTermDepth
            ||children>knownStack.size()-knownPending||children>512-termEdges)continue;
        for(size_t i=0;i<children;++i) {
          ++termEdges;knownStack[knownPending++]={frame.node[i],frame.depth+1};
        }
      }
      // Partial whitelist traversal is conservative; do not retain any Node
      // or unfinished traversal beyond this single request.
      knownPending=0;
    }
    const auto simpleOperator=[](Kind kind) {
      switch(kind) {
        case Kind::NOT:case Kind::AND:case Kind::OR:case Kind::XOR:
        case Kind::IMPLIES:case Kind::EQUAL:case Kind::DISTINCT:case Kind::ITE:
        case Kind::ADD:case Kind::MULT:case Kind::NONLINEAR_MULT:case Kind::SUB:
        case Kind::NEG:case Kind::DIVISION:case Kind::DIVISION_TOTAL:
        case Kind::INTS_DIVISION:case Kind::INTS_DIVISION_TOTAL:
        case Kind::INTS_MODULUS:case Kind::INTS_MODULUS_TOTAL:case Kind::ABS:
        case Kind::LT:case Kind::LEQ:case Kind::GT:case Kind::GEQ:
        case Kind::TO_REAL:case Kind::TO_INTEGER:case Kind::IS_INTEGER:
        case Kind::BITVECTOR_CONCAT:case Kind::BITVECTOR_COMP:
        case Kind::BITVECTOR_AND:case Kind::BITVECTOR_OR:case Kind::BITVECTOR_XOR:
        case Kind::BITVECTOR_NOT:case Kind::BITVECTOR_NAND:case Kind::BITVECTOR_NOR:
        case Kind::BITVECTOR_XNOR:case Kind::BITVECTOR_MULT:case Kind::BITVECTOR_NEG:
        case Kind::BITVECTOR_ADD:case Kind::BITVECTOR_SUB:case Kind::BITVECTOR_UDIV:
        case Kind::BITVECTOR_UREM:case Kind::BITVECTOR_SDIV:case Kind::BITVECTOR_SMOD:
        case Kind::BITVECTOR_SREM:case Kind::BITVECTOR_ASHR:case Kind::BITVECTOR_LSHR:
        case Kind::BITVECTOR_SHL:case Kind::BITVECTOR_ULE:case Kind::BITVECTOR_ULT:
        case Kind::BITVECTOR_UGE:case Kind::BITVECTOR_UGT:case Kind::BITVECTOR_SLE:
        case Kind::BITVECTOR_SLT:case Kind::BITVECTOR_SGE:case Kind::BITVECTOR_SGT:
          return true;
        default:return false;
      }
    };
    const auto safeTerm=[&](TNode root) {
      std::array<TermFrame,maxLiteralNodes> pending{};size_t size=1,localNodes=0;
      pending[0]={root,0};
      while(size) {
        if(termNodes>=maxTermNodes||localNodes>=maxLiteralNodes)return false;
        const auto frame=pending[--size];++termNodes;++localNodes;
        const auto kind=frame.node.getKind();
        if(kind==Kind::VARIABLE) {
          bool known=false;
          for(size_t i=0;i<knownVariableCount;++i)if(knownVariables[i]==frame.node){known=true;break;}
          if(!known)return false;
        } else if(kind==Kind::CONST_INTEGER||kind==Kind::CONST_RATIONAL) {
          const auto& value=frame.node.getConst<Rational>().getValue();
#ifdef CVC5_CLN_IMP
          // CLN signed integer_length<=511 implies magnitude at most512 bits.
          // These are shallow native numeric handles, not decimal conversion.
          if(cln::integer_length(cln::numerator(value))>511
              ||cln::integer_length(cln::denominator(value))>511)return false;
#elif defined(CVC5_GMP_IMP)
          if(mpz_sizeinbase(value.get_num_mpz_t(),2)>512
              ||mpz_sizeinbase(value.get_den_mpz_t(),2)>512)return false;
#else
          return false;
#endif
        } else if(kind==Kind::CONST_BITVECTOR) {
          if(frame.node.getConst<BitVector>().getSize()>512)return false;
        } else if(kind!=Kind::CONST_BOOLEAN&&!simpleOperator(kind))return false;
        const size_t children=frame.node.getNumChildren();
        if(children>maxTermChildren||(children&&frame.depth>=maxTermDepth)
            ||children>pending.size()-size||children>maxTermEdges-termEdges)return false;
        for(size_t i=0;i<children;++i) {
          ++termEdges;pending[size++]={frame.node[i],frame.depth+1};
        }
      }
      return true;
    };
    const auto full=[&]() {
      return context.clauses.size()>=nc::maxClauses
          ||*context.clauseRefsScanned>=nc::maxClauseRefs
          ||*context.literalReads>=nc::maxLiteralReads
          ||*context.clauseTextBytes>=nc::maxClauseTextBytes;
    };
    const auto consider=[&](Minisat::CRef ref,bool selectedReason) {
      if(full()||!visited.insert(ref).second)return;
      ++*context.clauseRefsScanned;
      constexpr size_t headerWords=sizeof(Minisat::Clause)/sizeof(uint32_t);
      if(ref==Minisat::CRef_Undef||ref==Minisat::CRef_Lazy
          ||ref>=d_solver.ca.size()||d_solver.ca.size()-ref<headerWords) {
        ++*context.incompleteClausesSkipped;return;
      }
      const auto& clause=d_solver.ca[ref];
      if(clause.mark()!=0||clause.reloced()||clause.size()<=0) {
        ++*context.incompleteClausesSkipped;return;
      }
      const size_t count=static_cast<size_t>(clause.size());
      if(count>nc::maxClauseLiterals||count>nc::maxLiteralReads-*context.literalReads) {
        ++*context.oversizeClausesSkipped;return;
      }
      if(headerWords+count+(clause.has_extra()?1u:0u)>d_solver.ca.size()-ref) {
        ++*context.incompleteClausesSkipped;return;
      }
      std::array<TNode,nc::maxClauseLiterals> nodes;
      bool relevant=selectedReason;
      for(size_t i=0;i<count;++i) {
        const auto literal=clause[static_cast<int>(i)];++*context.literalReads;
        const int v=Minisat::var(literal);
        if(v<0||v>=d_solver.nVars()||d_solver.steerIsEliminated(v)) {
          ++*context.incompleteClausesSkipped;return;
        }
        relevant=relevant||d_nodes.count(v+1)!=0;
        nodes[i]=d_proxy.steerMappedNode(MinisatSatSolver::toSatLiteral(literal));
        if(nodes[i].isNull()) {
          ++*context.incompleteClausesSkipped;return;
        }
      }
      if(!relevant)return;
      for(size_t i=0;i<count;++i) {
        if(!safeTerm(nodes[i])) {++*context.oversizeClausesSkipped;return;}
        // Even uncached type computation only sees the bounded supported
        // term subset; never start it before the structural preflight.
        if(!nodes[i].getType().isBoolean()) {++*context.incompleteClausesSkipped;return;}
      }
      // Only the bounded term subset above reaches the unchanged printer.
      // This is a structural work cap, not an asserted wall-time/WCET bound.
      msapi::detail::FormulaBuffer buffer(nc::maxClauseTextBytes-*context.clauseTextBytes);
      std::ostream out(&buffer);out.exceptions(std::ios_base::badbit|std::ios_base::failbit);
      try {
        if(count>1)out << "(or";
        for(size_t i=0;i<count;++i) { if(count>1)out << ' ';out << nodes[i]; }
        if(count>1)out << ')';
      } catch(const msapi::detail::FormulaLimitExceeded&) {
        ++*context.oversizeClausesSkipped;return;
      }
      if(buffer.exceeded()||!out) {++*context.oversizeClausesSkipped;return;}
      const auto& text=buffer.text();
      if(!clauseTexts.insert(text).second)return;
      context.clauses.push_back({text,clause.removable()?nc::DatabaseKind::Removable
          :nc::DatabaseKind::Persistent,clause.level(),selectedReason});
      *context.clauseTextBytes+=text.size();
    };
    for(size_t i=0;i<reasonCount&&!full();++i)consider(reasons[i],true);
    for(int i=0;i<d_solver.clauses_removable.size()&&!full();++i)
      consider(d_solver.clauses_removable[i],false);
    for(int i=0;i<d_solver.clauses_persistent.size()&&!full();++i)
      consider(d_solver.clauses_persistent[i],false);
  }
  void collectNativeContextCached(z3llm::SolverSnapshot& snapshot)const
  {
    namespace nc = ::steersmt::native_context;
    namespace cc = ::steersmt::cached_snapshot_clauses;
    cc::Counters accounting;
    auto& context=snapshot.nativeContext;
    context.requested=true;context.backend=nc::Backend::MiniSatCdclt;
    context.atomMetadataAvailable=true;context.clauseContextAvailable=true;
    context.allowedAtomCount=d_allowed.size();
    context.clauseRefsScanned=0;context.literalReads=0;context.clauseTextBytes=0;
    context.incompleteClausesSkipped=0;context.oversizeClausesSkipped=0;
    std::array<Minisat::CRef,nc::maxAtoms> reasons{};size_t reasonCount=0;
    const auto appendAtom=[&](const std::string& text,nc::AtomList list,size_t index) {
      if(context.atoms.size()>=nc::maxAtoms)return;
      const auto allowed=d_allowed.find(text);
      if(allowed==d_allowed.end())return;
      const int v=allowed->second-1;
      if(v<0||v>=d_solver.nVars())return;
      nc::AtomMetadata metadata;
      metadata.list=list;metadata.index=index;metadata.nativeVariable=v;
      metadata.introScope=d_solver.intro_level(v);
      const auto value=d_solver.value(v);
      if(value==Minisat::lbool(uint8_t(2))) {
        // cancelUntil deliberately leaves old level/reason/user-level slots;
        // they are not current assignment metadata and must not be exported.
        metadata.reasonKind=nc::ReasonKind::Unassigned;
      } else {
        metadata.value=value==Minisat::lbool(uint8_t(0));
        const int level=d_solver.level(v);
        if(level>=0)metadata.decisionLevel=static_cast<uint64_t>(level);
        metadata.userScope=d_solver.user_level(v);
        const auto reason=d_solver.vardata[v].d_reason;
        if(reason==Minisat::CRef_Undef)metadata.reasonKind=nc::ReasonKind::DecisionOrUnit;
        else if(reason==Minisat::CRef_Lazy)metadata.reasonKind=nc::ReasonKind::LazyTheory;
        else {
          metadata.reasonKind=nc::ReasonKind::NativeClause;
          reasons[reasonCount++]=reason;
        }
      }
      if(v<d_solver.activity.size()&&std::isfinite(d_solver.activity[v]))
        metadata.activity=d_solver.activity[v];
      context.atoms.push_back(std::move(metadata));
    };
    for(size_t i=0;i<snapshot.currentAssignment.size();++i)
      appendAtom(snapshot.currentAssignment[i].first,nc::AtomList::Assigned,i);
    for(size_t i=0;i<snapshot.unassignedAtoms.size();++i)
      appendAtom(snapshot.unassignedAtoms[i],nc::AtomList::Unassigned,i);

    std::set<Minisat::CRef> visited;
    std::set<std::string> clauseTexts;
    // The existing printer can traverse a DAG before its first output byte.
    // Bound the actual unfolded term view before invoking it. Unknown kinds,
    // parameterized operators, skolems and new variable names are conservative
    // omissions, never shortened clauses. All storage is request-local/fixed.
    constexpr size_t maxTermNodes=1024,maxTermEdges=1024;
    constexpr size_t maxLiteralNodes=128,maxTermDepth=32,maxTermChildren=32;
    struct TermFrame { TNode node{};size_t depth=0; };
    size_t termNodes=0,termEdges=0;
    std::array<TNode,128> knownVariables;size_t knownVariableCount=0;
    std::array<TNode,256> knownSeen;size_t knownSeenCount=0;
    std::array<TermFrame,256> knownStack{};size_t knownPending=0;
    // A variable printed inside an already complete <=2000-byte allowed atom
    // has a bounded printed name. No getName() (which copies) is used to size
    // previously unseen names. Context-only variables not found here are out.
    for(const auto& selected:d_nodes) {
      if(termNodes>=256||termEdges>=512)break;
      knownStack[knownPending++]={selected.second,0};
      while(knownPending&&termNodes<256&&termEdges<512) {
        const auto frame=knownStack[--knownPending];++termNodes;
        bool seen=false;
        for(size_t i=0;i<knownSeenCount;++i)if(knownSeen[i]==frame.node){seen=true;break;}
        if(seen)continue;
        if(knownSeenCount==knownSeen.size())break;
        knownSeen[knownSeenCount++]=frame.node;
        if(frame.node.getKind()==Kind::VARIABLE) {
          if(knownVariableCount<knownVariables.size())knownVariables[knownVariableCount++]=frame.node;
          continue;
        }
        const size_t children=frame.node.getNumChildren();
        if(children>maxTermChildren||frame.depth>=maxTermDepth
            ||children>knownStack.size()-knownPending||children>512-termEdges)continue;
        for(size_t i=0;i<children;++i) {
          ++termEdges;knownStack[knownPending++]={frame.node[i],frame.depth+1};
        }
      }
      // Partial whitelist traversal is conservative; do not retain any Node
      // or unfinished traversal beyond this single request.
      knownPending=0;
    }
    const auto simpleOperator=[](Kind kind) {
      switch(kind) {
        case Kind::NOT:case Kind::AND:case Kind::OR:case Kind::XOR:
        case Kind::IMPLIES:case Kind::EQUAL:case Kind::DISTINCT:case Kind::ITE:
        case Kind::ADD:case Kind::MULT:case Kind::NONLINEAR_MULT:case Kind::SUB:
        case Kind::NEG:case Kind::DIVISION:case Kind::DIVISION_TOTAL:
        case Kind::INTS_DIVISION:case Kind::INTS_DIVISION_TOTAL:
        case Kind::INTS_MODULUS:case Kind::INTS_MODULUS_TOTAL:case Kind::ABS:
        case Kind::LT:case Kind::LEQ:case Kind::GT:case Kind::GEQ:
        case Kind::TO_REAL:case Kind::TO_INTEGER:case Kind::IS_INTEGER:
        case Kind::BITVECTOR_CONCAT:case Kind::BITVECTOR_COMP:
        case Kind::BITVECTOR_AND:case Kind::BITVECTOR_OR:case Kind::BITVECTOR_XOR:
        case Kind::BITVECTOR_NOT:case Kind::BITVECTOR_NAND:case Kind::BITVECTOR_NOR:
        case Kind::BITVECTOR_XNOR:case Kind::BITVECTOR_MULT:case Kind::BITVECTOR_NEG:
        case Kind::BITVECTOR_ADD:case Kind::BITVECTOR_SUB:case Kind::BITVECTOR_UDIV:
        case Kind::BITVECTOR_UREM:case Kind::BITVECTOR_SDIV:case Kind::BITVECTOR_SMOD:
        case Kind::BITVECTOR_SREM:case Kind::BITVECTOR_ASHR:case Kind::BITVECTOR_LSHR:
        case Kind::BITVECTOR_SHL:case Kind::BITVECTOR_ULE:case Kind::BITVECTOR_ULT:
        case Kind::BITVECTOR_UGE:case Kind::BITVECTOR_UGT:case Kind::BITVECTOR_SLE:
        case Kind::BITVECTOR_SLT:case Kind::BITVECTOR_SGE:case Kind::BITVECTOR_SGT:
          return true;
        default:return false;
      }
    };
    cc::Outcome structuralFailure=cc::Outcome::StructuralShapeOrEdges;
    const auto safeTerm=[&](TNode root) {
      structuralFailure=cc::Outcome::StructuralShapeOrEdges;
      std::array<TermFrame,maxLiteralNodes> pending{};size_t size=1,localNodes=0;
      pending[0]={root,0};
      while(size) {
        if(termNodes>=maxTermNodes){structuralFailure=cc::Outcome::StructuralRequestNodes;return false;}
        if(localNodes>=maxLiteralNodes){structuralFailure=cc::Outcome::StructuralLiteralNodes;return false;}
        const auto frame=pending[--size];++termNodes;++localNodes;
        const auto kind=frame.node.getKind();
        if(kind==Kind::VARIABLE) {
          bool known=false;
          for(size_t i=0;i<knownVariableCount;++i)if(knownVariables[i]==frame.node){known=true;break;}
          if(!known){structuralFailure=cc::Outcome::StructuralUnknownVariable;return false;}
        } else if(kind==Kind::CONST_INTEGER||kind==Kind::CONST_RATIONAL) {
          const auto& value=frame.node.getConst<Rational>().getValue();
#ifdef CVC5_CLN_IMP
          // CLN signed integer_length<=511 implies magnitude at most512 bits.
          // These are shallow native numeric handles, not decimal conversion.
          if(cln::integer_length(cln::numerator(value))>511
              ||cln::integer_length(cln::denominator(value))>511){structuralFailure=cc::Outcome::StructuralNumericWidth;return false;}
#elif defined(CVC5_GMP_IMP)
          if(mpz_sizeinbase(value.get_num_mpz_t(),2)>512
              ||mpz_sizeinbase(value.get_den_mpz_t(),2)>512){structuralFailure=cc::Outcome::StructuralNumericWidth;return false;}
#else
          structuralFailure=cc::Outcome::StructuralNumericWidth;return false;
#endif
        } else if(kind==Kind::CONST_BITVECTOR) {
          if(frame.node.getConst<BitVector>().getSize()>512){structuralFailure=cc::Outcome::StructuralNumericWidth;return false;}
        } else if(kind!=Kind::CONST_BOOLEAN&&!simpleOperator(kind)){structuralFailure=cc::Outcome::StructuralUnsupportedKind;return false;}
        const size_t children=frame.node.getNumChildren();
        if(children>maxTermChildren||(children&&frame.depth>=maxTermDepth)
            ||children>pending.size()-size||children>maxTermEdges-termEdges)return false;
        for(size_t i=0;i<children;++i) {
          ++termEdges;pending[size++]={frame.node[i],frame.depth+1};
        }
      }
      return true;
    };
    const auto full=[&]() {
      return context.clauses.size()>=nc::maxClauses
          ||*context.clauseRefsScanned>=nc::maxClauseRefs
          ||*context.literalReads>=nc::maxLiteralReads
          ||*context.clauseTextBytes>=nc::maxClauseTextBytes;
    };
    // The buckets form an exclusive partition of counted unique references.
    // Duplicate refs and already-full calls are separately counted, not silently
    // included in the partition. No clock or expression enters these records.
    const auto reject=[&](cc::Outcome why,bool incomplete,bool oversize) {
      accounting.record(why);
      if(incomplete)++*context.incompleteClausesSkipped;
      if(oversize)++*context.oversizeClausesSkipped;
    };
    const auto consider=[&](Minisat::CRef ref,bool selectedReason) {
      ++accounting.referenceCalls;
      if(full()){++accounting.afterStop;return;}
      if(!visited.insert(ref).second){++accounting.duplicateRefs;return;}
      ++*context.clauseRefsScanned;
      constexpr size_t headerWords=sizeof(Minisat::Clause)/sizeof(uint32_t);
      if(ref==Minisat::CRef_Undef||ref==Minisat::CRef_Lazy
          ||ref>=d_solver.ca.size()||d_solver.ca.size()-ref<headerWords) {
        reject(cc::Outcome::InvalidReference,true,false);return;
      }
      const auto& clause=d_solver.ca[ref];
      if(clause.mark()!=0||clause.reloced()||clause.size()<=0) {
        reject(cc::Outcome::InactiveOrEmpty,true,false);return;
      }
      const size_t count=static_cast<size_t>(clause.size());
      if(count>nc::maxClauseLiterals) {reject(cc::Outcome::WidthLimit,false,true);return;}
      if(count>nc::maxLiteralReads-*context.literalReads) {
        reject(cc::Outcome::LiteralReadLimit,false,true);return;
      }
      if(headerWords+count+(clause.has_extra()?1u:0u)>d_solver.ca.size()-ref) {
        reject(cc::Outcome::AllocatorExtent,true,false);return;
      }
      struct Cached {const std::string* positive=nullptr;int signedVariable=0;};
      std::array<Cached,nc::maxClauseLiterals> cached{};
      std::array<TNode,nc::maxClauseLiterals> nodes;
      bool relevant=selectedReason;
      size_t cachedCount=0;
      for(size_t i=0;i<count;++i) {
        const auto literal=clause[static_cast<int>(i)];++*context.literalReads;
        const int v=Minisat::var(literal);
        if(v<0||v>=d_solver.nVars()) {reject(cc::Outcome::InvalidVariable,true,false);return;}
        if(d_solver.steerIsEliminated(v)) {reject(cc::Outcome::EliminatedLiteral,true,false);return;}
        const auto selected=d_nodes.find(v+1);
        relevant=relevant||selected!=d_nodes.end();
        if(selected!=d_nodes.end()) {
          ++accounting.selectedLiteralMatches;
          // A native variable number alone is not authority for reused text.
          // Require the current positive mapping to be the exact selected Node.
          const Node positive=d_proxy.steerMappedNode(SatLiteral(v));
          if(positive.isNull()||positive!=selected->second) {
            reject(cc::Outcome::CachedMappingMismatch,true,false);return;
          }
          const std::string* text=nullptr;
          for(const auto& allowed:d_allowed)if(allowed.second==v+1){text=&allowed.first;break;}
          const int signedVariable=Minisat::sign(literal)?-(v+1):(v+1);
          TypeNode type;
          const bool cachedBoolean=positive.getAttribute(expr::TypeAttr(),type)
              &&!type.isNull()&&type.isBoolean();
          if(text&&cc::validCachedLiteral(*text,signedVariable)&&cachedBoolean) {
            cached[i]={text,signedVariable};++cachedCount;++accounting.cachedLiteralMatches;
            continue;
          }
          // Missing cached type/text conservatively takes the UNCHANGED bounded
          // mapping/structural/type/printer path; never compute a type here.
          if(!cachedBoolean)++accounting.cachedTypeFallbacks;
          if(!text||!cc::validCachedLiteral(*text,signedVariable))++accounting.cachedTextFallbacks;
        }
        nodes[i]=d_proxy.steerMappedNode(MinisatSatSolver::toSatLiteral(literal));
        if(nodes[i].isNull()) {reject(cc::Outcome::UnmappedLiteral,true,false);return;}
      }
      if(!relevant){accounting.record(cc::Outcome::Irrelevant);return;}
      for(size_t i=0;i<count;++i) {
        if(cached[i].positive)continue;
        if(!safeTerm(nodes[i])) {reject(structuralFailure,false,true);return;}
        if(!nodes[i].getType().isBoolean()) {reject(cc::Outcome::NonBoolean,true,false);return;}
      }
      msapi::detail::FormulaBuffer buffer(nc::maxClauseTextBytes-*context.clauseTextBytes);
      std::ostream out(&buffer);out.exceptions(std::ios_base::badbit|std::ios_base::failbit);
      try {
        // All original native literals are written, in original order/sign.
        // Any failed literal rejects the WHOLE buffer; it is never projected.
        const bool complete=cc::writeCompleteClause(out,count,[&](size_t i,std::ostream& stream) {
          if(cached[i].positive)return cc::writeCachedLiteral(stream,*cached[i].positive,cached[i].signedVariable);
          stream<<nodes[i];return bool(stream);
        });
        if(!complete){reject(cc::Outcome::RenderLimitOrFailure,false,true);return;}
      } catch(const msapi::detail::FormulaLimitExceeded&) {
        reject(cc::Outcome::RenderLimitOrFailure,false,true);return;
      }
      if(buffer.exceeded()||!out) {reject(cc::Outcome::RenderLimitOrFailure,false,true);return;}
      const auto& text=buffer.text();
      if(!clauseTexts.insert(text).second){accounting.record(cc::Outcome::DuplicateText);return;}
      context.clauses.push_back({text,clause.removable()?nc::DatabaseKind::Removable
          :nc::DatabaseKind::Persistent,clause.level(),selectedReason});
      *context.clauseTextBytes+=text.size();
      accounting.exportedCachedLiterals+=cachedCount;
      accounting.record(cc::Outcome::Exported);
    };
    for(size_t i=0;i<reasonCount&&!full();++i)consider(reasons[i],true);
    for(int i=0;i<d_solver.clauses_removable.size()&&!full();++i)
      consider(d_solver.clauses_removable[i],false);
    for(int i=0;i<d_solver.clauses_persistent.size()&&!full();++i)
      consider(d_solver.clauses_persistent[i],false);
    nlohmann::json buckets=nlohmann::json::object();
    for(size_t i=0;i<cc::outcomeCount;++i)buckets[cc::outcomeNames[i]]=accounting.outcomes[i];
    nlohmann::json event={{"schema_version","minisat_cached_clause_context_v1"},
      {"pid",getpid()},{"backend","minisat_cdclt"},{"experiment_enabled",true},
      {"post_gate_only",true},{"fresh_clock_reads",0},{"allowed_atoms",d_allowed.size()},
      {"reference_calls",accounting.referenceCalls},{"duplicate_refs",accounting.duplicateRefs},
      {"calls_after_caps",accounting.afterStop},{"clause_refs_scanned",*context.clauseRefsScanned},
      {"literal_reads",*context.literalReads},{"complete_clauses",context.clauses.size()},
      {"clause_text_bytes",*context.clauseTextBytes},
      {"incomplete_clauses_skipped",*context.incompleteClausesSkipped},
      {"oversize_clauses_skipped",*context.oversizeClausesSkipped},
      {"selected_literal_matches",accounting.selectedLiteralMatches},
      {"cached_literal_matches",accounting.cachedLiteralMatches},
      {"cached_type_fallback_literals",accounting.cachedTypeFallbacks},
      {"cached_text_fallback_literals",accounting.cachedTextFallbacks},
      {"exported_cached_literals",accounting.exportedCachedLiterals},
      {"counted_reference_outcomes",buckets},
      {"outcome_partition_consistent",accounting.countedReferences()==*context.clauseRefsScanned},
      {"full_signed_literal_clause_export",true},
      {"caps",{{"atoms",nc::maxAtoms},{"clause_refs",nc::maxClauseRefs},
        {"literal_reads",nc::maxLiteralReads},{"clauses",nc::maxClauses},
        {"clause_literals",nc::maxClauseLiterals},{"text_bytes",nc::maxClauseTextBytes}}}};
    const std::string encoded=event.dump();
    if(encoded.size()<=4096)msapi::emitEvent("[steersmt-mini-cached-clauses] "+encoded);
  }
  void identity(uint64_t t)
  {
    const auto generation=msapi::enterFrontend("minisat_cdclt",&d_solver,d_epoch,t);
    if(generation!=d_generation)
    {
      if(d_request)finishRequest("frontend_identity_changed_response_discarded");
      d_generation=generation;d_lastSample=0;
      d_cheapPoll=0;d_cheapPollUntil=0;
      d_gate.reset(new ::steersmt::StallGate(msapi::stallConfig()));
    }
  }
  void noteObservationStopped(uint64_t t,bool claimed)
  {
    const uint64_t pid=static_cast<uint64_t>(getpid());
    if(d_observationStopLoggedPid==pid)return;
    d_observationStopLoggedPid=pid;
    const auto stage=msapi::stageBudgetSnapshot();
    nlohmann::json event={{"schema_version","steersmt_observation_stop_v1"},
      {"event","expensive_sampling_stopped"},{"frontend","minisat_cdclt"},
      {"pid",pid},{"context",reinterpret_cast<uintptr_t>(&d_solver)},
      {"epoch",d_epoch},{"identity_generation",d_generation},{"monotonic_ns",t},
      {"strategy_id",stage.strategy_id},{"stage_kind",stage.stage_kind},
      {"local_pending_request",false},{"local_finished",d_finished},{"global_claimed",claimed},
      {"expensive_sample_emitted",false},
      {"policy",::steersmt::postclaimObservationPolicy()},
      {"source_release",::steersmt::postclaimObservationSource()}};
    msapi::emitEvent("[steersmt-observation] "+event.dump());
  }
  ::steersmt::StallDecision sample(uint64_t t,bool safe,const char* point,bool terminal=false)
  {
    ::steersmt::StallDecision gate;
    if(msapi::timeoutRiskConfigured()||::steersmt::timeoutprobe::settings().enabled) {
      cvc5::internal::prop::steer::boundedstage::ScopedEnvironment observationEnvironment;
      namespace probe=::steersmt::timeoutprobe;
      static thread_local probe::Cadence cadence;
      const probe::Identity identity{uint64_t(getpid()),reinterpret_cast<uintptr_t>(&d_solver),d_epoch,d_generation};
      if(cadence.due(identity,t,terminal)) {
        const auto budget=msapi::stageBudgetSnapshot();
        const auto logic=d_proxy.steerLogic();const auto original=inputLogic();
        probe::Sample sample;sample.identity=identity;sample.sequence=cadence.sequence;
        sample.monotonic_ns=t;sample.query_start_ns=msapi::queryStartNs();
        sample.frontend="minisat_cdclt";sample.native_logic=logic.c_str();sample.input_logic=original.c_str();
        sample.native_point=point;sample.terminal=terminal;sample.safe_point=safe;
        sample.stage_kind=budget.stage_kind.c_str();sample.strategy_id=budget.strategy_id;
        sample.stage_remaining_s=budget.stage_remaining_s;
        sample.global_remaining_s=budget.global_remaining_s;sample.effective_remaining_s=budget.effective_remaining_s;
        sample.native_available=d_solver.conflicts>=0&&d_solver.decisions>=0&&d_solver.propagations>=0;
        if(sample.native_available) {
          sample.conflicts=d_solver.conflicts;sample.decisions=d_solver.decisions;
          sample.propagations=d_solver.propagations;
        }
        sample.native_vars=d_solver.nVars();sample.native_trail_size=d_solver.trail.size();
        sample.native_decision_level=d_solver.decisionLevel();sample.native_in_search=d_solver.minisat_busy;
        if(msapi::timeoutRiskConfigured())msapi::publishTimeoutRiskSample(sample);
        if(::steersmt::timeoutprobe::settings().enabled)(void)probe::emit(msapi::telemetryFd(),sample);
      }
      gate.reason="probe_only";return gate;
    }
    const bool claimed=msapi::requestClaimed();
    if(!::steersmt::shouldCollectExpensiveObservation(msapi::asyncEnabled(),
         bool(d_request),d_finished,claimed)) {
      noteObservationStopped(t,claimed);
      gate.reason="observation_stopped_no_pending";return gate;
    }
    if(const auto* deferred=::steersmt::deferExpensiveObservation(
         bool(d_request),elapsed(t),msapi::effectiveRemainingSeconds(),msapi::stallConfig())) {
      gate.reason=deferred;return gate;
    }
    if(!terminal&&d_lastSample&&t-d_lastSample<250000000ULL){gate.reason="sample_throttled";return gate;}
    if(!terminal)d_lastSample=t;
    ::steersmt::SearchSample value;value.monotonic_ns=t;value.epoch=d_epoch;
    timespec cpu{};if(!clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&cpu))value.process_cpu_ns=uint64_t(cpu.tv_sec)*1000000000ULL+cpu.tv_nsec;
    const bool available=d_solver.conflicts>=0&&d_solver.decisions>=0&&d_solver.propagations>=0;
    if(available){value.conflicts=d_solver.conflicts;value.decisions=d_solver.decisions;value.propagations=d_solver.propagations;}
    uint64_t hash=1469598103934665603ULL;
    for(int i=0;i<d_solver.trail.size();++i){const auto lit=d_solver.trail[i];hash^=uint64_t(Minisat::var(lit))*2+Minisat::sign(lit);hash*=1099511628211ULL;}
    value.observed_trail_hash=hash;value.observed_trail_size=d_solver.trail.size();
    size_t atoms=0;for(int v=0;v<d_solver.nVars();++v)if(validAtom(v))++atoms;
    const auto budget=msapi::stageBudgetSnapshot();
    std::string observed="terminal_not_admitted";
    ::steersmt::SparseLiaDecision sparse;
    if(!terminal)
    {
      observed=d_gate->observe(value);gate=d_gate->evaluate(t,elapsed(t),budget.effective_remaining_s,safe,atoms>0,msapi::asyncEnabled()&&msapi::requestClaimed());
      ::steersmt::SparseLiaObservation observation;observation.sample=value;observation.pid=getpid();
      observation.context=reinterpret_cast<uintptr_t>(&d_solver);observation.epoch_present=true;
      if(budget.strategy_id>=0)observation.strategy_id=budget.strategy_id;
      observation.stage_budget_kind=budget.stage_kind;observation.original_lia=inputLogic()=="QF_LIA";
      observation.native_lia=d_proxy.steerLogic()=="QF_LIA";
      observation.admitted_native_sample=observed=="first_sample"||observed=="sample_recorded"||observed=="epoch_reset"||observed=="counter_reset";
      observation.native_available=available;observation.safe_point=safe;observation.usable_atoms=atoms;
      observation.query_elapsed_s=elapsed(t);observation.global_remaining_s=budget.global_remaining_s;
      observation.stage_remaining_s=budget.stage_remaining_s;observation.effective_remaining_s=budget.effective_remaining_s;
      sparse=msapi::observeSparseNative(observation);
    }
    const bool legacy=gate.eligible;
    if(!terminal&&!gate.eligible&&sparse.eligible&&(!msapi::asyncEnabled()||!msapi::requestClaimed())){gate.eligible=true;gate.reason="sparse_lia_aggregate_v2";}
    if(!terminal&&msapi::sparseNiaEnabled()&&msapi::observeSparseNiaNative(value,
         "minisat_cdclt",d_proxy.steerLogic().c_str(),&d_solver,d_epoch,d_generation,
         observed=="first_sample"||observed=="sample_recorded"||observed=="epoch_reset"||observed=="counter_reset",
         available&&d_solver.minisat_busy,safe,atoms,budget,elapsed(t),gate.eligible)) {
      gate.eligible=true;gate.reason="sparse_nia_low_conflicts_high_decisions_v1";
    }
    if(!terminal&&msapi::lraCoarseEnabled()&&msapi::observeLraCoarseNative(value,
         "minisat_cdclt",d_proxy.steerLogic().c_str(),&d_solver,d_epoch,d_generation,
         observed=="first_sample"||observed=="sample_recorded"||observed=="epoch_reset"||observed=="counter_reset",
         available&&d_solver.minisat_busy,safe,atoms,budget,elapsed(t),gate.eligible)) {
      gate.eligible=true;gate.reason="lra_coarse_actual_endpoints_v23";
    }
    const auto nullable=[](const auto& x)->nlohmann::json{return x?nlohmann::json(*x):nlohmann::json(nullptr);};
    nlohmann::json row={{"schema_version","cvc5_minisat_async_v1"},{"backend","minisat"},{"mode",msapi::asyncEnabled()?"async":"shadow"},
      {"pid",getpid()},{"context",reinterpret_cast<uintptr_t>(&d_solver)},{"epoch",d_epoch},{"identity_generation",d_generation},
      {"monotonic_ns",t},{"process_cpu_ns",nullable(value.process_cpu_ns)},{"query_elapsed_s",elapsed(t)},
      {"conflicts",nullable(value.conflicts)},{"decisions",nullable(value.decisions)},{"propagations",nullable(value.propagations)},
      {"restarts",nullptr},{"native_search_starts",d_solver.starts},{"native_available",available},
      {"observed_trail_hash",hash},{"observed_trail_size",d_solver.trail.size()},{"usable_atoms",atoms},
      {"native_logic",d_proxy.steerLogic()},{"input_logic_metadata",inputLogic()},
      {"stage_budget_kind",budget.stage_kind},{"strategy_id",budget.strategy_id},{"global_remaining_s",budget.global_remaining_s},
      {"stage_remaining_s",nullable(budget.stage_remaining_s)},{"effective_remaining_s",budget.effective_remaining_s},
      {"safe_point",safe},{"safe_point_scope","nonfinal_minisat_local_clean_propagation; mutations_only_after_wrapper_unwind"},
      {"native_point",point},{"sample_event",observed},{"sample_admitted",!terminal&&(observed=="first_sample"||observed=="sample_recorded"||observed=="epoch_reset"||observed=="counter_reset")},
      {"gate_evaluated",!terminal},{"legacy_would_trigger",legacy},{"sparse_eligible",sparse.eligible},
      {"sparse_event_sequence",inputLogic()=="QF_LIA"?nlohmann::json(msapi::sparseSequence()):nlohmann::json(nullptr)},{"sparse_connected",true},
      {"would_trigger",terminal?nlohmann::json(nullptr):nlohmann::json(gate.eligible)},
      {"gate_reason",terminal?"terminal_not_evaluated":gate.reason},{"rate_clock","process_cpu"}};
    row["sparse_lia"]={{"applicable",sparse.applicable},{"eligible",sparse.eligible},{"reasons",sparse.reasons}};
    if(sparse.eligible)for(const auto& interval:sparse.intervals)row["sparse_lia"]["intervals"].push_back({
      {"from_monotonic_ns",interval.from.monotonic_ns},{"to_monotonic_ns",interval.to.monotonic_ns},
      {"actual_cpu_delta_s",interval.actual_cpu_delta_s},{"actual_wall_delta_s",interval.actual_wall_delta_s},
      {"actual_conflict_delta",interval.actual_conflict_delta},{"actual_decision_delta",interval.actual_decision_delta}});
    if(!msapi::asyncEnabled())row["api_calls"]=0;
    msapi::emitEvent("[steersmt-minisat-search] "+row.dump());
    return gate;
  }
  MinisatSatSolver& d_wrapper;Minisat::SimpSolver& d_solver;TheoryProxy& d_proxy;
  std::unique_ptr<::steersmt::StallGate> d_gate;
  std::unique_ptr<::steersmt::AsyncForkRequest> d_request;
  uint64_t d_epoch=0,d_lastSample=0,d_lastPoll=0,d_generation=0,d_started=0,d_requestEpoch=0,d_requestGeneration=0,d_requestConflicts=0;
  // Last full callback/deadline only: never admitted as native SearchSample time.
  uint64_t d_cheapPoll=0,d_cheapPollUntil=0;
  uint64_t d_observationStopLoggedPid=0;
  bool d_disabled=false,d_childSetupInProgress=false,d_first=true,d_finished=false,d_commit=false,d_guided=false,d_splitInstalled=false,d_negative=false,d_startedRequest=false,d_configLogged=false,d_offlineFinalWaited=false,d_guidedBacktrackLogged=false;
  size_t d_rejected=0;double d_latency=0;z3llm::LLMResponse d_response;
  std::map<std::string,int> d_allowed;std::map<int,Node> d_nodes;
  std::vector<std::vector<int>> d_candidates;std::vector<int> d_split;
};
}
#endif
