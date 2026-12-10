// Eager-BV asynchronous frontend. Public CaDiCaL mutation occurs only after
// a guided-child self-requested UNKNOWN. Pure OS fork/monitor occurs at a
// safe callback: parent and unguided keep the original native call stack.
#ifndef CVC5__PROP__CADICAL__BV_STEER_H
#define CVC5__PROP__CADICAL__BV_STEER_H
#include <cadical/cadical.hpp>
#include "prop/cadical/async_fork.h"
#include "prop/cadical/stall_gate.h"
#include "prop/cadical/postclaim_observation.h"
#include "prop/cadical/steer_async_api.h"
#include "prop/cadical/native_attribution_clock.h"
#include <string_view>
#include "prop/cadical/lazy_observation.h"
#include "prop/cadical/bv_high_conflict_config.h"
#include "prop/cadical/nia_request_scope.h"
#include "prop/cadical/bounded_formula.h"
#include "prop/cadical/timeout_probe.h"
#include "base/exception.h"
#include "prop/cadical/bv_high_conflict_gate.h"
#include "prop/cadical/llm_ipc.h"
#include "prop/cadical/steer_clause_parser.h"
#include "prop/cadical/accepted_candidate_budget.h"
#include "prop/guided_verification_budget.h"
#include "prop/cadical/joint_cover_host.h"
#include "prop/cadical/restart_handoff.h"
#include "prop/cadical/late_verified_lemma_import.h"
#include "prop/cadical/util.h"
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <type_traits>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <thread>
#include <unordered_map>

namespace cvc5::internal::prop::steer {
// The active frontend object and native solver have separate identities.
void publishEagerBvTimeoutRiskSample(const ::steersmt::timeoutprobe::Sample& sample,
                                     const void* frontend_context, const void* native_context);
}

namespace cvc5::internal::prop::bvsteer {
namespace api = cvc5::internal::prop::steer;
namespace lh = ::steersmt::lemmahandoff;
namespace ac = ::steersmt::attribution;
using Atoms = std::unordered_map<Node, SatLiteral>;

inline const char* env(const char* key, const char* fallback="")
{ const char* value=std::getenv(key);return value?value:fallback; }
inline uint64_t nowNs() { return ::steersmt::AsyncForkRequest::nowNs(); }
inline bool phaseSafe(const CaDiCaL::Solver::SteerSearchSnapshot& sample,
                      const CaDiCaL::Solver::SteerBvPhaseSnapshot& phase)
{
  return sample.available&&sample.in_search&&!sample.in_conflict
    &&phase.available&&phase.cdcl_search&&!phase.simplifying
    &&!phase.preprocessing&&!phase.local_search&&!phase.lucky&&!phase.lookahead;
}

class Frontend
{
 public:
  Frontend(CaDiCaL::Solver& solver,const Atoms& atoms)
    :d_solver(solver),d_atoms(atoms),d_gate(new ::steersmt::StallGate(api::stallConfig())){}
  void setAssertions(const std::vector<Node>& nodes,const std::string& logic)
  {
    d_formula.clear();
    try {
      d_logic=logic;
      for(const Node& assertion:nodes)
        if(!d_formula.appendAssert([&](std::ostream& out){out<<assertion;}))break;
    }catch(const Exception&){d_formula.discard();throw;}
     catch(...){d_formula.discard();}
  }
  void beginSolve(unsigned variables,const std::vector<SatLiteral>& assumptions)
  {guardObservation([&]{beginSolveImpl(variables,assumptions);});}
  bool poll(){bool result=false;guardObservation([&]{result=pollImpl();});return result;}
  void noteNativeSolve(){guardObservation([&]{++d_nativeSolveCalls;});}
  void nativeReturned(SatValue result)
  {
    if(!d_guided)return;
    try {
      if(!d_splitInstalled && result!=SAT_VALUE_UNKNOWN)
        branchUnknown("guided_unwind_did_not_return_unknown");
      // After installation, UNKNOWN ends this guided branch. Only the first
      // controlled UNKNOWN before installation may reach the commit boundary.
      if(d_splitInstalled && result==SAT_VALUE_UNKNOWN)
        branchUnknown("guided_native_unknown_after_split");
      if(result==SAT_VALUE_TRUE && !validateNativeSat())
        branchUnknown("guided_sat_split_model_rejected");
    }catch(...){branchUnknown("guided_native_result_observer_exception");}
  }
  [[noreturn]] void rejectPending(const char* reason){branchUnknown(reason);}
  void beginSolveImpl(unsigned variables,const std::vector<SatLiteral>& assumptions)
  {
    d_restartHandoff.reset();
    d_handoffAssumptionGuard.clear();
    if (lh::enabled() && lh::nativeState().context == &d_solver) {
      d_handoffAssumptionGuard.reserve(assumptions.size());
      for (const auto& literal : assumptions)
        d_handoffAssumptionGuard.push_back(-cadical::toCadicalLit(literal));
    }
    api::invalidateSparseLiaHistory("eager_bv_native_solve_begin"); // Leaving CDCL(T), never retain LIA history.
    if(d_request)
    {metrics((nowNs()-d_started)/1e9,"new_native_solve_response_discarded");d_request.reset();}
    if(!api::requestClaimed())d_finished=false;
    d_nativeSolveCalls=0;d_assumptionCount=assumptions.size();
    d_assumptionHash=1469598103934665603ULL;
    for(const auto& lit:assumptions){const int value=cadical::toCadicalLit(lit);d_assumptionHash^=uint64_t(std::abs(value))*2+uint64_t(value<0);d_assumptionHash*=1099511628211ULL;}
    if(!d_configLogged){
      d_configLogged=true;
      nlohmann::json config={{"schema_version","cvc5_eager_bv_config_v10"},{"pid",getpid()},
        {"context",reinterpret_cast<uintptr_t>(&d_solver)},{"fork_before_unwind",true},
        {"unguided_preserves_search",true},{"guided_only_unknown_unwind",true},
        {"full_trail_hash_available",false},{"native_qhead_available",false},
        {"mode",api::asyncEnabled()?"async":"shadow"},{"offline_stub",api::offlineStub()},
        {"real_http_enabled",api::asyncEnabled()&&!api::offlineStub()},{"one_global_claim",true},
        {"observation_policy",::steersmt::postclaimObservationPolicy()},
        {"observation_source_release",::steersmt::postclaimObservationSource()}};
      api::emitEvent("[steersmt-bv-config] "+config.dump());
    }
    d_variables=variables;d_epoch=nowNs();d_solveEpoch=d_epoch;d_lastSample=0;d_cdclEpoch=false;
    d_gate.reset(new ::steersmt::StallGate(api::stallConfig()));
    if(d_highConflict)d_highConflict->reset();
  }
  bool commitPending() const{return d_commit || d_restartHandoff.pending();}

  // Called from the existing terminator, on the native solver's own thread.
  bool pollImpl()
  {
    const uint64_t now=nowNs();
    const uint64_t generation=api::enterFrontend("eager_bv",this,d_solveEpoch,now);
    if(generation!=d_identityGeneration) {
      if(d_request&&d_identityGeneration) {
        metrics((now-d_started)/1e9,"frontend_identity_changed_response_discarded");
        d_request.reset();d_finished=true;
      }
      d_identityGeneration=generation;d_lastSample=0;
      d_gate.reset(new ::steersmt::StallGate(api::stallConfig()));
      if(d_highConflict)d_highConflict->reset();
    }
    const auto native=d_solver.steer_search_snapshot();
    const auto phase=d_solver.steer_bv_phase_snapshot();
    const bool safe=phaseSafe(native,phase);
    if (d_restartHandoff.poll(&d_solver,
        safe && remaining(now) >= ::steersmt::lateverifiedimport::minimumRemainingSeconds(api::stallConfig().min_branch_budget_s),
        now, [this](int var) { return handoffAtomId(var); })) return true;
    if(d_finished){sample(now,native,phase);return false;}
    if(d_request && (!d_lastPoll||now-d_lastPoll>=20000000ULL))
    {
      d_lastPoll=now;
      const auto result=d_request->pollResult();
      if(result.status!=::steersmt::AsyncForkRequest::Status::Pending
         &&result.status!=::steersmt::AsyncForkRequest::Status::Ready)
      {
        d_response.apiError=true;
        attributionEvent(ac::Event::RESPONSE_FAILED);
        api::emitEvent("[steersmt-bv] ASYNC_FAILED reason="+result.reason);
        metrics((now-d_started)/1e9,"request_failed_unguided_continues");
        d_request.reset();d_finished=true;return false;
      }
      if(result.status==::steersmt::AsyncForkRequest::Status::Ready && safe)
      {
        if(d_requestSolveEpoch!=d_solveEpoch)
        {attributionEvent(ac::Event::RESPONSE_FAILED);metrics(0,"native_solve_epoch_changed_response_discarded");finishRequest();return false;}
        if(!::steersmt::decodeResponse(result.payload,d_response,d_latency))
        { attributionEvent(ac::Event::RESPONSE_FAILED);d_response.apiError=true;metrics(0,"invalid_ipc");finishRequest();return false; }
        attributionEvent(d_response.valid&&!d_response.apiError?ac::Event::RESPONSE_OBSERVED:ac::Event::RESPONSE_FAILED);
        if(remaining(now)<api::stallConfig().min_branch_budget_s)
        { metrics(d_latency,"insufficient_branch_budget");finishRequest();return false; }
        // A native restart/backtrack may alter truth values; the constraint
        // remains the same mapped atom. Reject stale/inactive/root-fixed maps.
        std::map<std::string,int> stillValid;
        for(const auto& pair:d_allowed)
        {
          const auto value=d_solver.steer_literal_snapshot(pair.second);
          if(value.available&&value.active&&!value.root_fixed)stillValid.insert(pair);
        }
        std::set<std::vector<int>> seen;
        const auto candidateBudget=(d_response.valid&&!d_response.apiError)
            ?::cvc5::internal::prop::steer::candidatebudget::read()
            : ::cvc5::internal::prop::steer::candidatebudget::Settings{};
        if(d_response.valid&&!d_response.apiError&&candidateBudget.valid)for(const auto& lemma:d_response.lemmas)
        {
          auto candidate=api::clause(lemma.clause,stillValid);
          if(candidate.empty()){++d_rejected;continue;}
          auto key=candidate;std::sort(key.begin(),key.end());
          if(key.size()==1)key[0]=std::abs(key[0]);
          if(!seen.insert(key).second){++d_rejected;continue;}
          d_candidates.push_back(std::move(candidate));
          attributionEvent(ac::Event::CANDIDATE_ACCEPTED,int(d_candidates.size()-1));
          if(d_candidates.size()==candidateBudget.limit)break;
        }
        ::cvc5::internal::prop::steer::candidatebudget::report(candidateBudget,d_candidates.size(),"eager_bv");
        api::emitEvent("[steersmt-bv] ASYNC_RESULT helper_reaped=1 current_conflicts="
           +std::to_string(native.conflicts)+" request_conflicts="+std::to_string(d_requestConflicts));
        d_request.reset();
        if(d_candidates.empty())
        { metrics(d_latency,"no_accepted_candidate_unguided_continues");d_finished=true;return false; }
        d_finished=true;
        // Parent and unguided must return directly from this callback, not
        // fall through to sampling with the old pre-monitor timestamp.
        return forkAtCleanPoll();
      }
    }
    auto gate=sample(now,native,phase);
    const bool control=api::timeOnlyControlEnabled();
    std::string legacyReason;bool legacyEligible=false;
    if(control){legacyReason=gate.reason;legacyEligible=gate.eligible;gate.eligible=api::timeOnlyControlClockReached(now);gate.reason="time_only_control";}
    if(api::timeoutRiskConfigured()){gate.eligible=api::timeoutRiskDue(now);gate.reason="whole_query_timeout_risk";}
    // Timer shadow borrows the real pool but returns before CAS/helper.
    if(!api::asyncEnabled()&&!control)return false;
    if(d_request||api::requestClaimed()||(control&&!api::asyncEnabled()&&api::timeOnlyControlShadowRecorded()))return false;
    const bool forced=!api::timeoutRiskConfigured()&&!control&&api::offlineStub()&&!std::strcmp(env("CVC5_STEER_STUB_FORCE_GATE"),"1");
    if((!gate.eligible&&!forced)||!safe)return false;
    if(control&&!api::timeOnlyControlPoolAttempt(now,safe,"eager_bv",this,d_solveEpoch,d_identityGeneration))return false;
    if(api::timeoutRiskConfigured()&&!api::timeoutRiskPoolAttempt(now,safe,"eager_bv",this,d_solveEpoch,d_identityGeneration))return false;
    if(remaining(now)<api::stallConfig().request_timeout_s+api::stallConfig().min_branch_budget_s)return false;
    if(!api::queryCallFloorAllows(now))return false;
    const ::steersmt::niascope::Identity requestIdentity{uint64_t(getpid()),
      reinterpret_cast<uintptr_t>(this),d_solveEpoch,d_identityGeneration,"eager_bv"};
    if(!::steersmt::niascope::allowRequest(requestIdentity,
        [](const std::string& event){api::emitEvent(event);}))return false;
    z3llm::SolverSnapshot snapshot;
    snapshot.logic=d_logic;snapshot.nativeCountersAvailable=true;
    snapshot.nativeClauseCountAvailable=false;snapshot.totalConflicts=native.conflicts;
    snapshot.totalDecisions=native.decisions;snapshot.totalRestarts=native.restarts;
    snapshot.nativeDecisionDepth=native.decision_level;
    snapshot.effectiveRemainingSeconds=api::effectiveRemainingSeconds();
    snapshot.guidanceGateReason=forced?"offline_forced":gate.reason;
    snapshot.elapsedSeconds=elapsed(now);snapshot.numVars=d_variables;
    std::map<std::string,int> available;
    for(const auto& atom:d_atoms)
    {
      const int literal=cadical::toCadicalLit(atom.second);
      const auto value=d_solver.steer_literal_snapshot(literal);
      if(!value.available||!value.active||value.root_fixed)continue;
      std::string text;
      try{text=api::parse(atom.first.toString()).str();}catch(...){continue;}
      if(text.size()>2000)continue;
      available.emplace(text,literal);
    }
    for(const auto& atom:available)
    {
      const auto value=d_solver.steer_literal_snapshot(atom.second);
      if(value.value && snapshot.currentAssignment.size()<30)
        snapshot.currentAssignment.emplace_back(atom.first,value.value>0);
      else if(!value.value && snapshot.unassignedAtoms.size()<50)
        snapshot.unassignedAtoms.push_back(atom.first);
      else continue;
      d_allowed.insert(atom);
    }
    if(d_allowed.empty())return false;
    snapshot.numTheoryAtoms=d_allowed.size();
    const std::string& formula=d_formula.text();
    snapshot.formulaSummary=formula;
    if(control&&!api::recordTimeOnlyControlReady(nowNs(),safe,d_allowed.size(),"eager_bv",this,d_solveEpoch,d_identityGeneration,snapshot.logic.c_str(),legacyReason.c_str(),legacyEligible)){d_allowed.clear();return false;}
    if(!api::asyncEnabled()){d_allowed.clear();return false;}
    if(api::timeoutRiskConfigured()&&!api::recordTimeoutRiskReady(nowNs(),safe,d_allowed.size(),"eager_bv",this,d_solveEpoch,d_identityGeneration)){d_allowed.clear();return false;}
    if(!api::tryClaimRequest()){d_allowed.clear();return false;}
    if(::steersmt::native_context::parse(std::getenv("CVC5_STEER_NATIVE_CONTEXT")).enabled) {
      namespace nc=::steersmt::native_context;
      auto& context=snapshot.nativeContext;
      context.requested=true;context.backend=nc::Backend::EagerBv;
      context.atomMetadataAvailable=true;context.clauseContextAvailable=false;
      context.allowedAtomCount=d_allowed.size();
      const auto append=[&](const std::string& text,nc::AtomList list,size_t index) {
        if(context.atoms.size()>=nc::maxAtoms)return;
        const auto found=d_allowed.find(text);if(found==d_allowed.end())return;
        const int literal=found->second;
        nc::AtomMetadata metadata;metadata.list=list;metadata.index=index;
        metadata.nativeVariable=literal<0?-int64_t(literal):int64_t(literal);
        const auto actual=d_solver.steer_literal_snapshot(literal);
        if(actual.available&&actual.active) {
          if(actual.value) {
            metadata.value=actual.value>0;metadata.decisionLevel=actual.level;
            metadata.reasonKind=nc::ReasonKind::NativeAssignment;
          } else metadata.reasonKind=nc::ReasonKind::Unassigned;
        }
        context.atoms.push_back(std::move(metadata));
      };
      for(size_t i=0;i<snapshot.currentAssignment.size();++i)
        append(snapshot.currentAssignment[i].first,nc::AtomList::Assigned,i);
      for(size_t i=0;i<snapshot.unassignedAtoms.size();++i)
        append(snapshot.unassignedAtoms[i],nc::AtomList::Unassigned,i);
    }
    d_request.reset(new ::steersmt::AsyncForkRequest());
    d_started=nowNs();d_requestConflicts=native.conflicts;d_requestSolveEpoch=d_solveEpoch;
    const bool started=api::startClaimedRequest(*d_request,snapshot,formula,d_allowed.begin()->first);
    if(!started)
    { d_response.apiError=true;api::reportRequestMetrics(0,d_response,"bv_helper_start_failed",0);finishRequest();return false; }
    d_attributionHelperPid=d_request->helperPid();
    attributionEvent(ac::Event::HELPER_SPAWN);
    api::emitEvent("[steersmt-bv] GATE kind="+std::string(control?"time_only_control":"dynamic_stall")+" elapsed="+std::to_string(elapsed(now))
      +" assigned="+std::to_string(snapshot.currentAssignment.size())
      +" unassigned="+std::to_string(snapshot.unassignedAtoms.size())
      +" conflicts="+std::to_string(native.conflicts)+" forced_offline="+(forced?"1":"0"));
    api::emitEvent("[steersmt-bv] ASYNC_REQUEST helper_pid="+std::to_string(d_request->helperPid())
      +" native_continues=1 one_global_claim=1");
    metrics(0,api::offlineStub()?"offline_request_pending":"api_in_progress");
    return false;
  }

  void nativeFinished(){guardObservation([&]{nativeFinishedImpl();});}
  void nativeFinishedImpl()
  {
    if(d_request)
    {
      metrics((nowNs()-d_started)/1e9,"native_finished_response_discarded");
      d_request.reset();
    }
    d_commit=false;d_finished=true;
  }

  // Only the assigned guided child reaches this boundary. No second fork.
  void commitAtUnknownBoundary()
  {try{commitAtUnknownBoundaryImpl();}catch(...){branchUnknown("guided_commit_exception");}}
  void commitAtUnknownBoundaryImpl()
  {
    if (d_restartHandoff.pending()) {
      const auto native = d_solver.steer_search_snapshot();
      d_restartHandoff.commit(&d_solver, native.available && !native.in_search
          && remaining(nowNs()) >= ::steersmt::lateverifiedimport::minimumRemainingSeconds(api::stallConfig().min_branch_budget_s),
          [this](int var) { return handoffAtomId(var); },
          [this](const std::vector<int>& clause) {
            // F and the original native assumptions entail the returned
            // clause. Guard its persistent SAT copy so later assumption
            // sets cannot accidentally inherit a stronger formula.
            for (int literal : d_handoffAssumptionGuard) d_solver.add(literal);
            for (int literal : clause) d_solver.add(literal);
            d_solver.add(0);
          }, api::emitEvent, nowNs);
      return;
    }
    if(!d_commit||!d_guided||d_split.empty())branchUnknown("missing_guided_assignment");
    if(::steersmt::jointcover::enabled()) {
      namespace jc=::steersmt::jointcover;const auto& state=jc::childAssignment();
      if(!state.active||!state.plan.valid||state.plan.scope.backend!=jc::Backend::EagerBv
         ||state.plan.scope.context!=reinterpret_cast<uintptr_t>(&d_solver)
         ||(state.branch.role!=jc::Role::JointPositive&&state.branch.role!=jc::Role::Negative)
         ||d_negative!=(state.branch.role==jc::Role::Negative))
        branchUnknown("missing_or_mismatched_joint_assignment");
    }
    d_commit=false;d_finished=true;
    const auto native=d_solver.steer_search_snapshot();
    if(!native.available||native.in_search||remaining(nowNs())<api::stallConfig().min_branch_budget_s)
      branchUnknown("invalid_or_expired_guided_boundary");
    for(int literal:d_split){
      const auto value=d_solver.steer_literal_snapshot(literal);
      if(!value.available||!value.active||value.root_fixed)branchUnknown("stale_guided_literal");
    }
    if(api::offlineStub()&&!std::strcmp(env("CVC5_STEER_STUB_COMMIT_REJECT"),"1"))
      branchUnknown("offline_guided_commit_rejected");
    api::emitEvent("[steersmt-bv] SAFE_BOUNDARY api_state=unknown guided_only=1 assigned_side_only=1 assumptions_reapply_required=1");
    if(::steersmt::jointcover::enabled()&&::steersmt::jointcover::childAssignment().active
          &&::steersmt::jointcover::childAssignment().branch.role==::steersmt::jointcover::Role::JointPositive) {
      const auto& jointState=::steersmt::jointcover::childAssignment();
      for(size_t c=0;c<jointState.plan.clause_count;++c) {
        for(size_t i=0;i<jointState.plan.clauses[c].size;++i)d_solver.add(jointState.plan.clauses[c].literals[i]);
        d_solver.add(0);
      }
    } else {
    if(!d_negative){for(int literal:d_split)d_solver.add(literal);d_solver.add(0);}
    else for(int literal:d_split){d_solver.add(-literal);d_solver.add(0);}
    }
    if(::steersmt::jointcover::enabled()&&::steersmt::jointcover::childAssignment().active) {
      auto& state=::steersmt::jointcover::childAssignment();state.installed=true;
      ::steersmt::jointcover::emitBranch(state.plan,state.branch,true);
    }
    d_splitInstalled=true;d_childSetupInProgress=false;
  }
  bool forkAtCleanPoll()
  {
    const auto native=d_solver.steer_search_snapshot();
    const auto phase=d_solver.steer_bv_phase_snapshot();
    if(!phaseSafe(native,phase)||remaining(nowNs())<api::stallConfig().min_branch_budget_s)
    {metrics(d_latency,"expired_clean_poll_parent_resume");return false;}
    ChildSignalMask mask;
    if(!mask.valid||!forkSafe()){metrics(d_latency,"fork_process_contract_rejected");return false;}
    // V31 opt-in complete cover; the legacy pair path below remains default.
    namespace jc=::steersmt::jointcover;
    const bool joint=jc::enabled();
    namespace gb=::steersmt::guided_budget;
    const auto cap=joint?gb::Limit{}:gb::Limit::configured();
    jc::Plan jointPlan;
    if(joint) {
      const auto stage=api::stageBudgetSnapshot();
      jointPlan=jc::makePlan(d_candidates,jc::Scope{uint64_t(getpid()),
        reinterpret_cast<uintptr_t>(&d_solver),d_solveEpoch,d_identityGeneration,
        stage.strategy_id,jc::Backend::EagerBv});
      if(!jointPlan.valid){metrics(d_latency,"invalid_joint_cover_plan_parent_resume");return false;}
      jc::emitPlan(jointPlan,"eager_bv");
    }
    jc::Ledger jointLedger(jointPlan);
    const auto before=searchFingerprint();
    api::emitEvent("[steersmt-bv] PREFORK_SEARCH pid="+std::to_string(getpid())
      +" context="+std::to_string(reinterpret_cast<uintptr_t>(&d_solver))+" epoch="+std::to_string(d_solveEpoch)
      +" generation="+std::to_string(d_identityGeneration)+" state="+before);
    api::emitAcceptedCandidates(d_candidates,d_allowed,"eager_bv");
    std::cout.flush();std::cerr.flush();fflush(nullptr);
    std::vector<Child> children;children.reserve(7);
    static_assert(std::is_nothrow_move_constructible<Child>::value);
    static_assert(std::is_nothrow_default_constructible<std::string>::value);
    ChildrenOwner owner{children,getpid()};
    lh::ForkPair handoff(!joint, &d_solver, d_candidates,
                         [this](int var) { return handoffAtomId(var); });
    attributionEvent(ac::Event::PREFORK);
    for(int branch=-1;branch<(joint?int(jointPlan.clause_count+1):int(2*d_candidates.size()));++branch)
    {
      if(!forkSafe()||remaining(nowNs())<api::stallConfig().min_branch_budget_s)break;
      const auto jointBranch=joint?jointPlan.branch(size_t(branch+1)):jc::Branch{};
      const int candidateId=joint?jointBranch.candidate:(branch<0?-1:branch/2);
      const bool negative=joint?jointBranch.role==jc::Role::Negative:(branch>=0&&branch%2==1);
      FILE* file=tmpfile();if(!file){if(branch<0)break;continue;}
      const int fd=dup(fileno(file));fclose(file);if(fd<0){if(branch<0)break;continue;}
      auto authority = handoff.authorityFor(candidateId);
      const pid_t parent=getpid();
      const auto verifyWindow=cap.start(candidateId>=0);
      const pid_t pid=fork();
      if(pid==0)
      {
        if(prctl(PR_SET_PDEATHSIG,SIGKILL)!=0||getppid()!=parent)_exit(1);
        d_childSetupInProgress=true;
        for(auto& child:children){if(child.fd>=0)close(child.fd);child.fd=-1;}
        children.clear();
        if(dup2(fd,STDOUT_FILENO)<0)_exit(1);close(fd);
        handoff.adoptChild(candidateId, negative, authority);
        const bool guided=branch>=0;
        if(guided){
          d_guided=true;api::markGuidedChild();d_negative=negative;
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
        api::emitEvent("[steersmt-bv] FORK branch="+std::to_string(branch)
          +" candidate="+std::to_string(joint?candidateId:(branch<0?-1:branch/2))
          +" side="+(joint?std::string(jc::roleName(jointBranch.role)):(branch<0?std::string("unguided"):branch%2?"negative":"positive"))
          +" fork_before_unwind=1 permanent_native_clauses_pending="+(guided?"1":"0")
          +" original_search_preserved="+(guided?"0":"1"));
        if(joint)jc::emitBranch(jointPlan,jointBranch,false);
        if(api::offlineStub())
        {
          if(!std::strcmp(env("CVC5_STEER_STUB_ALL_UNKNOWN"),"1"))
          {std::cout<<"unknown"<<std::endl;_exit(1);}
          unsigned delay=std::strtoul(env(branch<0?"CVC5_STEER_STUB_UNGUIDED_DELAY_MS":
                        (joint?negative:bool(branch%2))?"CVC5_STEER_STUB_NEGATIVE_DELAY_MS":"CVC5_STEER_STUB_POSITIVE_DELAY_MS","0"),nullptr,10);
          std::this_thread::sleep_for(std::chrono::milliseconds(std::min(5000U,delay)));
        }
        if(!guided){verifyPreservedSearch(before,"unguided_resume");d_childSetupInProgress=false;return false;}
        api::emitEvent("[steersmt-bv] CONTROLLED_UNWIND guided_only=1 native_mutation=0 final_sat_cache_reused=0");
        return true;
      }
      if (branch < 0) handoff.parentAfterUnguidedFork(pid);
      if(pid<0){close(fd);if(branch<0)break;continue;}
      if (authority) authority->adoptCoordinator(pid);
      children.push_back({pid,fd,candidateId,negative,false,{},
                          std::move(authority),verifyWindow});
      attributionEvent(ac::Event::BRANCH_START,candidateId,negative,pid);
    }
    if(children.empty()){verifyPreservedSearch(before,"fork_failed_parent_resume");metrics(d_latency,"fork_failed_unguided_resume");return false;}
    while(true)
    {
      size_t pending=0;std::string verdict,winner;
      lh::ForkPair::ProofBatch proofs{};
      for(auto& child:children)
      {
        if(child.done)continue;
        int status=0;const pid_t found=waitpid(child.pid,&status,WNOHANG);
        if(found==0||(found<0&&errno==EINTR)) {
          // Only the sole owner acts on its exact unreaped child.
          // Keep it pending for the original verdict and reap path.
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
          const std::string observed=readVerdict(child.fd);
          if(WEXITSTATUS(status)==0)child.verdict=observed;
          else if(WEXITSTATUS(status)==1&&observed=="unknown")child.verdict="unknown";
        }
        attributionEvent(ac::Event::BRANCH_RESULT,child.candidate,child.negative,child.pid,child.verdict,found>0?status:-1);
        api::emitEvent("[steersmt-bv] BRANCH_RESULT candidate="+std::to_string(child.candidate)
          +" negative="+(child.negative?"1":"0")+" verdict="+(child.verdict.empty()?"error":child.verdict)
          +" wait_status="+(found>0?std::to_string(status):"unavailable"));
        lh::ForkPair::confirm(proofs, child.authority, child.candidate,
                             child.negative, found, status, child.verdict);
        if(joint) {
          const auto slot=jointPlan.slot(child.candidate,child.negative);
          (void)jointLedger.record(slot,jointPlan,jc::parseVerdict(child.verdict.c_str()),
            found>0&&WIFEXITED(status)&&WEXITSTATUS(status)==0);
          const auto reduced=jointLedger.reduce();
          if(reduced!=jc::Verdict::Unknown){verdict=reduced==jc::Verdict::Sat?"sat":"unsat";
            winner=reduced==jc::Verdict::Sat?(child.candidate==-1?"unguided_sat":child.candidate==-2?"joint_positive_sat":"joint_negative_sat_candidate_"+std::to_string(child.candidate))
              :(jointLedger.results[0]==jc::Verdict::Unsat?"unguided_unsat":"joint_cover_complete_unsat");break;}
        } else {
        if(child.verdict=="sat")
        {verdict="sat";winner=child.candidate<0?"unguided_sat":child.negative?"negative_sat":"positive_sat";break;}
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
      if (verdict.empty() && pending && remaining(nowNs()) > 0)
        handoff.send(proofs, api::emitEvent, nowNs);
      if(!verdict.empty())
      {cleanup(children);metrics(d_latency,winner);std::cout<<verdict<<std::endl;_exit(0);}
      if(!pending||remaining(nowNs())<=0)
      {cleanup(children);verifyPreservedSearch(before,"parent_resume");metrics(d_latency,"all_branches_inconclusive_original_parent_resume");return false;}
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  bool validateNativeSat()
  {
    if(!d_guided)return true;
    bool result=false;
    try {
      if(!d_splitInstalled)throw std::runtime_error("split_missing");
      if(api::offlineStub()&&(!std::strcmp(env("CVC5_STEER_STUB_MODEL_FAULT"),"exception")
         ||!std::strcmp(env("CVC5_STEER_STUB_MODEL_FAULT"),"missing")))
        throw std::runtime_error("offline_model_failure");
      if(::steersmt::jointcover::enabled()) {
        namespace jc=::steersmt::jointcover;const auto& state=jc::childAssignment();
        result=state.active&&state.installed&&state.plan.scope.context==reinterpret_cast<uintptr_t>(&d_solver)
          &&state.plan.scope.backend==jc::Backend::EagerBv
          &&jc::modelSatisfies(state.plan,state.branch,[&](int literal) {
            const int value=d_solver.val(literal);
            return value==literal?jc::Truth::True:value==-literal?jc::Truth::False:jc::Truth::Unknown;
          });
        jc::emitModelCheck(state,result);
      } else {
      if(d_negative)result=true;
      for(int literal:d_split){const int value=d_solver.val(literal);
        if(d_negative){if(value!=-literal){result=false;break;}}
        else if(value==literal)result=true;
      }
      }
    }catch(...){result=false;}
    api::emitEvent(std::string("[steersmt-bv] SPLIT_MODEL_CHECK result=")+(result?"true":"rejected_unknown"));
    return result;
  }

 private:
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
    ac::emit(event,ac::Backend::EagerBv,api::queryStartNs(),getpid(),d_attributionHelperPid,
             candidate,side,branchPid,outcome,waitStatus,api::telemetryFd());
  }
  struct Child {
    pid_t pid;
    int fd, candidate;
    bool negative, done;
    std::string verdict;
    std::optional<lh::GuidedProofAuthority> authority;
    ::steersmt::guided_budget::Window verifyWindow;
  };
  void noteVerificationCancellation(const Child& child,int result,int signalError)const noexcept
  {
    const int fd=api::telemetryFd();
    struct stat status{};
    if(fd<0||::fstat(fd,&status)!=0||!S_ISREG(status.st_mode))return;
    ac::Buffer record;
    record.literal("[steersmt-guided-verify] backend=eager_bv event=cancel query_start_ns=");
    record.number(api::queryStartNs());
    record.literal(" monotonic_observed_ns=");record.number(nowNs());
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
  std::optional<uint64_t> handoffAtomId(int variable) const
  {
    // CaDiCaL external variable IDs are stable for this exact native solver
    // and solve token. Require membership in the original accepted atom map.
    if (variable <= 0 || static_cast<unsigned>(variable) > d_variables)
      return std::nullopt;
    const auto native = d_solver.steer_literal_snapshot(variable);
    if (!native.available || !native.active) return std::nullopt;
    for (const auto& atom : d_allowed)
      if (std::abs(atom.second) == variable) return static_cast<uint64_t>(variable);
    return std::nullopt;
  }
  lh::RestartHandoff d_restartHandoff;
  std::vector<int> d_handoffAssumptionGuard;
  static std::string readVerdict(int fd)
  {
    std::string text;char buffer[4096];off_t offset=0;
    while(text.size()<1048576){const ssize_t n=pread(fd,buffer,sizeof(buffer),offset);if(n<=0)break;text.append(buffer,n);offset+=n;}
    if(text.size()>=1048576)return {};
    std::istringstream lines(text);std::string line,answer;unsigned count=0;
    while(std::getline(lines,line))if(line=="sat"||line=="unsat"||line=="unknown"){++count;answer=line;}
    return count==1?answer:std::string();
  }
  struct ChildSignalMask {
    sigset_t oldmask{};bool valid=false;
    ChildSignalMask(){sigset_t block;sigemptyset(&block);sigaddset(&block,SIGCHLD);valid=sigprocmask(SIG_BLOCK,&block,&oldmask)==0;}
    ~ChildSignalMask(){if(valid)sigprocmask(SIG_SETMASK,&oldmask,nullptr);}
  };
  struct ChildrenOwner {
    std::vector<Child>& children;pid_t owner;
    ~ChildrenOwner(){if(getpid()==owner)cleanup(children);}
  };
  static bool forkSafe() {
    struct sigaction action{};
    if(sigaction(SIGCHLD,nullptr,&action)!=0||action.sa_handler==SIG_IGN||(action.sa_flags&SA_NOCLDWAIT))return false;
    DIR* directory=opendir("/proc/self/task");if(!directory)return false;
    unsigned count=0;while(auto* entry=readdir(directory))if(entry->d_name[0]!='.')++count;
    closedir(directory);return count==1;
  }
  static void cleanup(std::vector<Child>& children)
  {
    for(auto& child:children){
      if(!child.done){int status=0;pid_t found;do{found=waitpid(child.pid,&status,WNOHANG);}while(found<0&&errno==EINTR);
        if(found==0){kill(child.pid,SIGKILL);while(waitpid(child.pid,&status,0)<0&&errno==EINTR){}}
        child.done=true;
      }
      if(child.fd>=0){close(child.fd);child.fd=-1;}
    }
  }
  [[noreturn]] void branchUnknown(const char* reason) {
    const char prefix[]="[steersmt-bv] GUIDED_REJECT reason=";const char suffix[]=" unconstrained_resume=0\n";
    (void)write(api::telemetryFd(),prefix,sizeof(prefix)-1);(void)write(api::telemetryFd(),reason,std::strlen(reason));
    (void)write(api::telemetryFd(),suffix,sizeof(suffix)-1);
    const char answer[]="unknown\n";(void)write(STDOUT_FILENO,answer,sizeof(answer)-1);_exit(1);
  }
  template<class Action> void guardObservation(Action action) {
    if(d_disabled)return;
    try{action();}catch(...){
      d_disabled=true;d_request.reset();
      const char message[]="[steersmt-bv] FRONTEND_EXCEPTION disabled=1 native_solve_exception_not_caught=1\n";
      (void)write(api::telemetryFd(),message,sizeof(message)-1);
      if(d_guided||d_childSetupInProgress)branchUnknown("frontend_child_exception");
    }
  }
  std::string searchFingerprint()const {
    const auto n=d_solver.steer_search_snapshot();
    nlohmann::json j={{"native_available",n.available},{"wrapper_native_solve_calls",d_nativeSolveCalls},
      {"wrapper_assumption_count",d_assumptionCount},{"wrapper_assumption_hash",d_assumptionHash},
      {"full_trail_hash",nullptr},{"native_qhead",nullptr},{"native_solve_calls",nullptr},
      {"strategy_id",api::stageBudgetSnapshot().strategy_id}};
    j["conflicts"]=n.available?nlohmann::json(n.conflicts):nlohmann::json(nullptr);
    j["decisions"]=n.available?nlohmann::json(n.decisions):nlohmann::json(nullptr);
    j["restarts"]=n.available?nlohmann::json(n.restarts):nlohmann::json(nullptr);
    j["search_propagations"]=n.available?nlohmann::json(n.search_propagations):nlohmann::json(nullptr);
    j["trail_size"]=n.available?nlohmann::json(n.trail_size):nlohmann::json(nullptr);
    j["decision_level"]=n.available?nlohmann::json(n.decision_level):nlohmann::json(nullptr);
    j["in_search"]=n.available?nlohmann::json(n.in_search):nlohmann::json(nullptr);
    j["in_conflict"]=n.available?nlohmann::json(n.in_conflict):nlohmann::json(nullptr);
    const auto phase=d_solver.steer_bv_phase_snapshot();
    j["phase_available"]=phase.available;
    j["cdcl_phase"]=phase.available?nlohmann::json(phase.cdcl_search):nlohmann::json(nullptr);
    j["simplifying"]=phase.available?nlohmann::json(phase.simplifying):nlohmann::json(nullptr);
    j["preprocessing"]=phase.available?nlohmann::json(phase.preprocessing):nlohmann::json(nullptr);
    j["local_search"]=phase.available?nlohmann::json(phase.local_search):nlohmann::json(nullptr);
    j["lucky"]=phase.available?nlohmann::json(phase.lucky):nlohmann::json(nullptr);
    j["lookahead"]=phase.available?nlohmann::json(phase.lookahead):nlohmann::json(nullptr);
    j["displayed_literal_state"]=nlohmann::json::array();
    for(const auto& atom:d_allowed){const auto v=d_solver.steer_literal_snapshot(atom.second);
      nlohmann::json item={{"external_literal",atom.second},{"available",v.available}};
      item["active"]=v.available?nlohmann::json(v.active):nlohmann::json(nullptr);
      item["root_fixed"]=v.available?nlohmann::json(v.root_fixed):nlohmann::json(nullptr);
      item["value"]=v.available?nlohmann::json(v.value):nlohmann::json(nullptr);
      item["level"]=v.available?nlohmann::json(v.level):nlohmann::json(nullptr);
      j["displayed_literal_state"].push_back(std::move(item));
    }
    return j.dump();
  }
  void verifyPreservedSearch(const std::string& before,const char* where) {
    const auto after=searchFingerprint();const bool same=before==after;
    api::emitEvent(std::string("[steersmt-bv] PRESERVED_SEARCH pid=")+std::to_string(getpid())
      +" context="+std::to_string(reinterpret_cast<uintptr_t>(&d_solver))+" epoch="+std::to_string(d_solveEpoch)
      +" generation="+std::to_string(d_identityGeneration)+" where="+where+" equal="+(same?"1":"0")+" before="+before+" after="+after);
    if(!same)branchUnknown("recorded_search_invariant_failed");
  }
  double elapsed(uint64_t now)const{return now>=api::queryStartNs()?(now-api::queryStartNs())/1e9:0.;}
  double remaining(uint64_t)const{return api::effectiveRemainingSeconds();}
  void metrics(double latency,const std::string& winner)
  {api::reportRequestMetrics(latency,d_response,"bv_"+winner,api::offlineStub()?0:1,d_rejected);}
  void finishRequest(){d_request.reset();d_finished=true;}
  void noteObservationStopped(uint64_t now,bool claimed)
  {
    const uint64_t pid=static_cast<uint64_t>(getpid());
    if(d_observationStopLoggedPid==pid)return;
    d_observationStopLoggedPid=pid;
    const auto stage=api::stageBudgetSnapshot();
    nlohmann::json event={{"schema_version","steersmt_observation_stop_v1"},
      {"event","expensive_sampling_stopped"},{"frontend","eager_bv"},
      {"pid",pid},{"context",reinterpret_cast<uintptr_t>(&d_solver)},
      {"epoch",d_solveEpoch},{"identity_generation",d_identityGeneration},{"monotonic_ns",now},
      {"strategy_id",stage.strategy_id},{"stage_kind",stage.stage_kind},
      {"local_pending_request",false},{"local_finished",d_finished},{"global_claimed",claimed},
      {"expensive_sample_emitted",false},
      {"policy",::steersmt::postclaimObservationPolicy()},
      {"source_release",::steersmt::postclaimObservationSource()}};
    api::emitEvent("[steersmt-observation] "+event.dump());
  }
  ::steersmt::StallDecision sample(uint64_t now,
      const CaDiCaL::Solver::SteerSearchSnapshot& native,
      const CaDiCaL::Solver::SteerBvPhaseSnapshot& phase)
  {
    if(api::timeoutRiskConfigured()||::steersmt::timeoutprobe::settings().enabled) {
      cvc5::internal::prop::steer::boundedstage::ScopedEnvironment observationEnvironment;
      namespace probe=::steersmt::timeoutprobe;
      static thread_local probe::Cadence cadence;
      const probe::Identity identity{uint64_t(getpid()),reinterpret_cast<uintptr_t>(&d_solver),d_solveEpoch,d_identityGeneration};
      if(cadence.due(identity,now)) {
        const auto budget=api::stageBudgetSnapshot();
        probe::Sample sample;sample.identity=identity;sample.sequence=cadence.sequence;
        sample.monotonic_ns=now;sample.query_start_ns=api::queryStartNs();
        sample.frontend="eager_bv";sample.native_logic=d_logic.c_str();sample.input_logic=env("CVC5_STEER_INPUT_LOGIC","missing");
        sample.native_point="native_terminator";sample.safe_point=phaseSafe(native,phase);
        sample.stage_kind=budget.stage_kind.c_str();sample.strategy_id=budget.strategy_id;
        sample.stage_remaining_s=budget.stage_remaining_s;
        sample.global_remaining_s=budget.global_remaining_s;sample.effective_remaining_s=budget.effective_remaining_s;
        sample.native_available=native.available;
        if(native.available) {
          sample.conflicts=native.conflicts;sample.decisions=native.decisions;
          sample.propagations=native.search_propagations;sample.restarts=native.restarts;
          sample.native_trail_size=native.trail_size;sample.native_decision_level=native.decision_level;
          sample.native_in_search=native.in_search;sample.native_in_conflict=native.in_conflict;
        }
        if(phase.available) sample.native_cdcl_phase=phase.cdcl_search;
        if(api::timeoutRiskConfigured())api::publishEagerBvTimeoutRiskSample(sample,this,&d_solver);
        if(::steersmt::timeoutprobe::settings().enabled)(void)probe::emit(api::telemetryFd(),sample);
      }
      ::steersmt::StallDecision out;out.reason="probe_only";return out;
    }
    const bool claimed=api::requestClaimed();
    if(!::steersmt::shouldCollectExpensiveObservation(api::asyncEnabled(),
         bool(d_request),d_finished,claimed)) {
      noteObservationStopped(now,claimed);
      ::steersmt::StallDecision stopped;stopped.reason="observation_stopped_no_pending";
      return stopped;
    }
    if(const auto* deferred=::steersmt::deferExpensiveObservation(
         bool(d_request),elapsed(now),remaining(now),api::stallConfig())) {
      ::steersmt::StallDecision stopped;stopped.reason=deferred;return stopped;
    }
    const bool pure=phase.available&&phase.cdcl_search&&!phase.simplifying&&!phase.preprocessing
       &&!phase.local_search&&!phase.lucky&&!phase.lookahead;
    if(!pure)
    {
      // Not a request/commit point. Keep this native solve's counter epoch:
      // short inprocessing is part of measured process CPU; long gaps are
      // rejected by the common StallGate max_sample_gap rule. Do not invent
      // a new solver epoch at every native simplification/rephase operation.
      if(!d_lastRaw||double(now-d_lastRaw)/1e9>=api::stallConfig().sample_period_s)
      {
        d_lastRaw=now;const auto stage=api::stageBudgetSnapshot();
        nlohmann::json log={{"schema_version","cvc5_bv_async_v2"},{"pid",getpid()},
          {"mode",api::asyncEnabled()?"async":"shadow"},{"logic",d_logic},
          {"monotonic_ns",now},{"query_elapsed_s",elapsed(now)},{"epoch",d_epoch},
          {"native_solve_epoch",d_solveEpoch},{"native_available",native.available},
          {"sample_event","phase_non_cdcl"},{"sample_admitted",false},
          {"safe_point",false},{"native_in_search",native.in_search},{"native_in_conflict",native.in_conflict},
          {"native_search_phase","non_cdcl"},{"native_cdcl_phase",false},
          {"gate_evaluated",false},{"would_trigger",nullptr},{"skip_reason","phase_non_cdcl"},
          {"sampling_policy","native_cdcl_callbacks_process_cpu_clock"},
          {"rate_clock","process_cpu"},{"one_global_claim",api::requestClaimed()},
          {"global_remaining_s",stage.global_remaining_s},{"effective_remaining_s",stage.effective_remaining_s},
          {"strategy_id",stage.strategy_id},{"stage_kind",stage.stage_kind},
          {"phase_available",phase.available},{"simplifying",phase.simplifying},
          {"preprocessing",phase.preprocessing},{"local_search",phase.local_search},
          {"lucky",phase.lucky},{"lookahead",phase.lookahead}};
        log["stage_remaining_s"]=stage.stage_remaining_s?nlohmann::json(*stage.stage_remaining_s):nlohmann::json(nullptr);
        log["conflicts"]=native.available?nlohmann::json(native.conflicts):nlohmann::json(nullptr);
        log["decisions"]=native.available?nlohmann::json(native.decisions):nlohmann::json(nullptr);
        log["restarts"]=native.available?nlohmann::json(native.restarts):nlohmann::json(nullptr);
        log["propagations"]=native.available?nlohmann::json(native.search_propagations):nlohmann::json(nullptr);
        timespec cpu{};log["process_cpu_ns"]=!clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&cpu)
          ?nlohmann::json(uint64_t(cpu.tv_sec)*1000000000ULL+cpu.tv_nsec):nlohmann::json(nullptr);
        api::emitEvent("[steersmt-bv-async] "+log.dump());
      }
      return {};
    }
    if(!d_cdclEpoch){d_epoch=now;d_lastSample=0;d_cdclEpoch=true;}
    if(d_lastSample&&double(now-d_lastSample)/1e9<api::stallConfig().sample_period_s)return {};
    d_lastSample=now;d_lastRaw=now;
    ::steersmt::SearchSample sample;sample.monotonic_ns=now;sample.epoch=d_epoch;
    timespec cpu{};if(!clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&cpu))
      sample.process_cpu_ns=uint64_t(cpu.tv_sec)*1000000000ULL+cpu.tv_nsec;
    if(native.available){sample.conflicts=native.conflicts;sample.decisions=native.decisions;
      sample.restarts=native.restarts;sample.propagations=native.search_propagations;}
    uint64_t hash=1469598103934665603ULL,assigned=0,usable=0;
    for(const auto& atom:d_atoms)
    {
      const int lit=cadical::toCadicalLit(atom.second);
      const auto value=d_solver.steer_literal_snapshot(lit);
      if(!value.available||!value.active||value.root_fixed)continue;
      ++usable;if(!value.value)continue;++assigned;
      hash^=uint64_t(std::abs(lit))*2+uint64_t(value.value<0);hash*=1099511628211ULL;
    }
    sample.observed_trail_hash=hash;sample.observed_trail_size=assigned;
    const std::string observed=d_gate->observe(sample);
    auto decision=d_gate->evaluate(now,elapsed(now),remaining(now),phaseSafe(native,phase),usable>0,api::requestClaimed());
    const auto stage=api::stageBudgetSnapshot();
    std::optional<::steersmt::StallDecision> legacyDecision;
    std::optional<::steersmt::bvhighconflict::Decision> highConflict;
    const auto& highConfig=::steersmt::bvhighconflict::settings();
    if(highConfig.enabled&&highConfig.valid&&highConfig.original_bv()&&d_logic=="QF_BV") {
      if(!d_highConflict)d_highConflict.reset(new ::steersmt::bvhighconflict::HighConflictGate(
          api::stallConfig().warmup_s,true));
      ::steersmt::bvhighconflict::Observation observation;
      observation.identity={getpid(),reinterpret_cast<uintptr_t>(this),d_solveEpoch,
          d_identityGeneration,stage.strategy_id,stage.stage_kind};
      observation.s=sample;observation.original_bv=true;observation.native_bv=true;
      observation.admitted=true;observation.native_available=native.available;
      observation.safe=phaseSafe(native,phase);observation.claimed=api::requestClaimed();
      observation.atoms=usable;observation.elapsed=elapsed(now);
      observation.remaining=stage.effective_remaining_s;
      observation.budget_known=stage.stage_kind=="unbounded"
          ||(stage.stage_kind=="finite"&&stage.stage_remaining_s.has_value());
      legacyDecision=decision;
      highConflict=d_highConflict->observe(observation);
      if(!decision.eligible&&highConflict->eligible) {
        decision.eligible=true;decision.reason="bv_sustained_high_conflict_activity";
      }
    } else if(d_highConflict)d_highConflict->reset();
    nlohmann::json log={{"schema_version","cvc5_bv_async_v2"},{"pid",getpid()},
      {"mode",api::asyncEnabled()?"async":"shadow"},{"logic",d_logic},
      {"gate_evaluated",true},{"sampling_policy","native_cdcl_callbacks_process_cpu_clock"},
      {"epoch",d_epoch},{"monotonic_ns",now},{"query_elapsed_s",elapsed(now)},
      {"native_solve_epoch",d_solveEpoch},{"native_available",native.available},
      {"native_cdcl_phase",pure},{"native_search_phase","cdcl"},
      {"safe_point",phaseSafe(native,phase)},{"native_in_search",native.in_search},{"native_in_conflict",native.in_conflict},
      {"sample_admitted",true},{"skip_reason",nullptr},
      {"usable_mapped_atoms",usable},{"observed_trail_size",assigned},{"observed_trail_hash",hash},
      {"sample_event",observed},{"gate_reason",decision.reason},{"would_trigger",decision.eligible},
      {"rate_clock","process_cpu"},{"one_global_claim",api::requestClaimed()},
      {"global_remaining_s",stage.global_remaining_s},{"effective_remaining_s",stage.effective_remaining_s},
      {"strategy_id",stage.strategy_id},{"stage_kind",stage.stage_kind}};
    log["stage_remaining_s"]=stage.stage_remaining_s?nlohmann::json(*stage.stage_remaining_s):nlohmann::json(nullptr);
    log["conflicts"]=native.available?nlohmann::json(native.conflicts):nlohmann::json(nullptr);
    log["decisions"]=native.available?nlohmann::json(native.decisions):nlohmann::json(nullptr);
    log["restarts"]=native.available?nlohmann::json(native.restarts):nlohmann::json(nullptr);
    log["propagations"]=native.available?nlohmann::json(native.search_propagations):nlohmann::json(nullptr);
    log["process_cpu_ns"]=sample.process_cpu_ns?nlohmann::json(*sample.process_cpu_ns):nlohmann::json(nullptr);
    if(highConflict) {
      nlohmann::json endpoints=nlohmann::json::array();
      for(const auto& edge:highConflict->edges)endpoints.push_back({
        {"monotonic_ns",edge.monotonic_ns},{"process_cpu_ns",*edge.process_cpu_ns},
        {"conflicts",*edge.conflicts}});
      log["high_conflict_fallback"]={{"schema_version","bv_high_conflict_sample_v1"},
        {"source_release","v13_bv_high_conflict_20261110"},{"eligible",highConflict->eligible},
        {"reason",highConflict->reason},{"warmup_s",api::stallConfig().warmup_s},
        {"original_input_logic",highConfig.input_logic},{"context",reinterpret_cast<uintptr_t>(this)},
        {"identity_generation",d_identityGeneration},
        {"max_usable_mapped_atoms",highConflict->history_available?nlohmann::json(highConflict->max_atoms):nlohmann::json(nullptr)},
        {"observed_epoch_conflicts",highConflict->history_available?nlohmann::json(highConflict->epoch_conflicts):nlohmann::json(nullptr)},
        {"actual_endpoints",endpoints},{"actual_window_cpu_s",highConflict->cpu_s},
        {"window_conflicts_per_cpu_s",highConflict->rates}};
      log["legacy_gate_reason"]=legacyDecision->reason;log["legacy_would_trigger"]=legacyDecision->eligible;
      log["selected_gate_path"]=legacyDecision->eligible?"legacy":(highConflict->eligible?"bv_high_conflict":"none");
    }
    api::emitEvent("[steersmt-bv-async] "+log.dump());return decision;
  }
  CaDiCaL::Solver& d_solver;const Atoms& d_atoms;api::BoundedFormula d_formula;std::string d_logic;
  std::unique_ptr<::steersmt::StallGate> d_gate;
  std::unique_ptr<::steersmt::bvhighconflict::HighConflictGate> d_highConflict;
  std::unique_ptr<::steersmt::AsyncForkRequest> d_request;
  std::map<std::string,int> d_allowed;std::vector<std::vector<int>> d_candidates;
  z3llm::LLMResponse d_response;double d_latency=0;
  uint64_t d_epoch=0,d_lastSample=0,d_lastRaw=0,d_lastPoll=0,d_started=0,d_requestConflicts=0;
  uint64_t d_solveEpoch=0,d_requestSolveEpoch=0;
  unsigned d_variables=0;size_t d_rejected=0;
  bool d_cdclEpoch=false,d_commit=false,d_finished=false;
  uint64_t d_identityGeneration=0;
  uint64_t d_observationStopLoggedPid=0;
  uint64_t d_nativeSolveCalls=0,d_assumptionHash=0;size_t d_assumptionCount=0;
  bool d_configLogged=false,d_disabled=false,d_guided=false,d_negative=false;
  bool d_childSetupInProgress=false,d_splitInstalled=false;
  std::vector<int> d_split;
};
}
#endif
