// Request/fork-only telemetry for the independent complete-cover candidate.
#ifndef CVC5_PROP_CADICAL_JOINT_COVER_HOST_H
#define CVC5_PROP_CADICAL_JOINT_COVER_HOST_H
#include "prop/cadical/joint_cover.h"
#include "prop/cadical/steer_async_api.h"
#include "vendor/json.hpp"
#include <unistd.h>
namespace steersmt::jointcover {
inline nlohmann::json scopeJson(const Scope&s) {
 return {{"parent_pid",s.parent_pid},{"context",s.context},{"fork_epoch",s.epoch},
  {"fork_generation",s.generation},{"strategy_id",s.strategy},
  {"backend",static_cast<unsigned>(s.backend)}};
}
inline void emitPlan(const Plan&p,const char*frontend) {
 nlohmann::json event={{"schema_version","joint_cover_plan_v31"},{"pid",getpid()},
  {"frontend",frontend},{"scope",scopeJson(p.scope)},{"valid",p.valid},
  {"clause_count",p.clause_count},{"branch_count",p.branchCount()},
  {"joint_constraint","and_of_original_or_clauses"},
  {"negative_constraints","one_complement_unit_per_original_literal"},
  {"UNSAT_rule","unguided_unsat_or_joint_and_all_negatives_unsat"},
  {"original_snapshot_and_same_fork_scope",true},
  {"CPU_affinity_inherited_unchanged",true}};
 event["clauses"]=nlohmann::json::array();event["branches"]=nlohmann::json::array();
 for(std::size_t c=0;c<p.clause_count;++c){nlohmann::json clause=nlohmann::json::array();
  for(std::size_t i=0;i<p.clauses[c].size;++i)clause.push_back(p.clauses[c].literals[i]);
  event["clauses"].push_back(clause);
 }
 for(std::size_t slot=0;slot<p.branchCount();++slot){auto b=p.branch(slot);
  event["branches"].push_back({{"slot",slot},{"role",roleName(b.role)},{"candidate_id",b.candidate}});
 }
 cvc5::internal::prop::steer::emitEvent("[steersmt-joint-cover-plan] "+event.dump());
}
inline void emitBranch(const Plan&p,Branch branch,bool installed) {
 nlohmann::json event={{"schema_version","joint_cover_branch_v31"},{"pid",getpid()},
  {"scope",scopeJson(p.scope)},{"role",roleName(branch.role)},
  {"candidate_id",branch.candidate},{"constraint_installed",installed}};
 cvc5::internal::prop::steer::emitEvent("[steersmt-joint-cover-branch] "+event.dump());
}
inline void emitModelCheck(const ChildAssignment&s,bool accepted) {
 nlohmann::json event={{"schema_version","joint_cover_model_check_v31"},{"pid",getpid()},
  {"scope",scopeJson(s.plan.scope)},{"role",roleName(s.branch.role)},
  {"candidate_id",s.branch.candidate},{"all_original_OR_clauses_required",s.branch.role==Role::JointPositive},
  {"installed",s.installed},{"accepted",accepted}};
 cvc5::internal::prop::steer::emitEvent("[steersmt-joint-cover-model] "+event.dump());
}
inline void emitReduction(const Ledger&ledger,Verdict verdict) {
 nlohmann::json event={{"schema_version","joint_cover_reduction_v31"},{"pid",getpid()},
  {"scope",scopeJson(ledger.plan.scope)},{"UNSAT_requires_all_negatives",true},
  {"verdict",verdict==Verdict::Sat?"sat":verdict==Verdict::Unsat?"unsat":"unknown"},
  {"results",nlohmann::json::array()}};
 for(std::size_t slot=0;slot<ledger.plan.branchCount();++slot)
  event["results"].push_back({{"slot",slot},{"role",roleName(ledger.plan.branch(slot).role)},
   {"recorded",ledger.seen[slot]},{"verdict",ledger.results[slot]==Verdict::Sat?"sat":ledger.results[slot]==Verdict::Unsat?"unsat":"unknown"}});
 cvc5::internal::prop::steer::emitEvent("[steersmt-joint-cover-reduction] "+event.dump());
}
}
#endif
