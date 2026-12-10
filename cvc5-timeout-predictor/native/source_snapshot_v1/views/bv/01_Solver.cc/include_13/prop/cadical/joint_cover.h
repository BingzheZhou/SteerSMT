// Experimental request-only complete-cover partition. No native class fields.
#ifndef CVC5_PROP_CADICAL_JOINT_COVER_H
#define CVC5_PROP_CADICAL_JOINT_COVER_H
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <type_traits>
namespace steersmt::jointcover {
constexpr std::size_t maxClauses=3,maxLiterals=4,maxBranches=5;
struct Settings {bool valid=true,enabled=false,explicit_environment=false;};
inline Settings parse(const char* raw)noexcept {
 if(!raw)return {};
 if(raw[0]=='0'&&raw[1]=='\0')return {true,false,true};
 if(raw[0]=='1'&&raw[1]=='\0')return {true,true,true};
 return {false,false,true};
}
inline const Settings& settings()noexcept {
 static const Settings result=parse(std::getenv("CVC5_STEER_JOINT_COVER"));return result;
}
inline bool enabled()noexcept{return settings().valid&&settings().enabled;}
enum class Backend:std::uint8_t{Unknown,MiniSat,CadicalCdclt,EagerBv};
enum class Role:std::uint8_t{Invalid,Unguided,JointPositive,Negative};
enum class Truth:std::uint8_t{Unknown,False,True};
enum class Verdict:std::uint8_t{Unknown,Sat,Unsat};
struct Scope {
 std::uint64_t parent_pid=0,context=0,epoch=0,generation=0;
 std::int64_t strategy=-1;Backend backend=Backend::Unknown;
};
inline bool sameScope(const Scope&a,const Scope&b)noexcept {
 return a.parent_pid==b.parent_pid&&a.context==b.context&&a.epoch==b.epoch
  &&a.generation==b.generation&&a.strategy==b.strategy&&a.backend==b.backend;
}
struct Clause {std::array<int,maxLiterals> literals{};std::size_t size=0;};
struct Branch {Role role=Role::Invalid;int candidate=-3;};
struct Plan {
 Scope scope{};std::array<Clause,maxClauses> clauses{};
 std::size_t clause_count=0;bool valid=false;
 std::size_t branchCount()const noexcept{return valid?clause_count+2:0;}
 Branch branch(std::size_t slot)const noexcept {
  if(!valid||slot>=branchCount())return {};
  if(slot==0)return {Role::Unguided,-1};
  if(slot==1)return {Role::JointPositive,-2};
  return {Role::Negative,static_cast<int>(slot-2)};
 }
 std::size_t slot(int candidate,bool negative)const noexcept {
  if(candidate==-1&&!negative)return 0;
  if(candidate==-2&&!negative)return 1;
  if(negative&&candidate>=0&&static_cast<std::size_t>(candidate)<clause_count)
   return static_cast<std::size_t>(candidate)+2;
  return maxBranches;
 }
};
template<class Candidates> Plan makePlan(const Candidates& candidates,Scope scope)noexcept {
 Plan out;out.scope=scope;
 if(scope.parent_pid==0||scope.context==0||scope.epoch==0||scope.backend==Backend::Unknown
    ||candidates.empty()||candidates.size()>maxClauses)return out;
 out.clause_count=candidates.size();
 for(std::size_t c=0;c<out.clause_count;++c){
  if(candidates[c].empty()||candidates[c].size()>maxLiterals)return out;
  out.clauses[c].size=candidates[c].size();
  for(std::size_t i=0;i<out.clauses[c].size;++i){
   const int literal=candidates[c][i];
   if(literal==0||literal==std::numeric_limits<int>::min())return out;
   out.clauses[c].literals[i]=literal;
  }
 }
 out.valid=true;return out;
}
inline bool samePlan(const Plan&a,const Plan&b)noexcept {
 if(!a.valid||!b.valid||!sameScope(a.scope,b.scope)||a.clause_count!=b.clause_count)return false;
 for(std::size_t c=0;c<a.clause_count;++c){
  if(a.clauses[c].size!=b.clauses[c].size)return false;
  for(std::size_t i=0;i<a.clauses[c].size;++i)
   if(a.clauses[c].literals[i]!=b.clauses[c].literals[i])return false;
 }
 return true;
}
inline const char* roleName(Role role)noexcept {
 switch(role){case Role::Unguided:return "unguided";case Role::JointPositive:return "joint_positive";case Role::Negative:return "negative";default:return "invalid";}
}
inline Verdict parseVerdict(const char* text)noexcept {
 if(!std::strcmp(text,"sat"))return Verdict::Sat;
 if(!std::strcmp(text,"unsat"))return Verdict::Unsat;
 return Verdict::Unknown;
}
// Each result is bound by the parent to one private child FD of this exact plan.
// A nonzero exit, missing child, wrong scope, or unknown never certifies UNSAT.
struct Ledger {
 Plan plan{};std::array<Verdict,maxBranches> results{};
 std::array<bool,maxBranches> seen{};bool invalid=false;
 explicit Ledger(const Plan&p)noexcept:plan(p){}
 bool record(std::size_t slot,const Plan&source,Verdict verdict,bool normal_exit_zero)noexcept {
  if(!plan.valid||slot>=plan.branchCount()||!samePlan(source,plan))return false;
  if(seen[slot]){invalid=true;return false;}
  seen[slot]=true;results[slot]=normal_exit_zero?verdict:Verdict::Unknown;return true;
 }
 Verdict reduce()const noexcept {
  if(!plan.valid||invalid)return Verdict::Unknown;
  for(std::size_t i=0;i<plan.branchCount();++i)if(results[i]==Verdict::Sat)return Verdict::Sat;
  if(results[0]==Verdict::Unsat)return Verdict::Unsat;
  for(std::size_t i=1;i<plan.branchCount();++i)
   if(!seen[i]||results[i]!=Verdict::Unsat)return Verdict::Unknown;
  return Verdict::Unsat;
 }
};
// The getter evaluates the SIGNED literal in an actual native model.
// Joint-positive is AND of the original OR clauses, never one flattened OR.
template<class Getter> bool modelSatisfies(const Plan&p,Branch branch,Getter get) {
 if(!p.valid)return false;
 if(branch.role==Role::Unguided)return true;
 if(branch.role==Role::JointPositive){
  for(std::size_t c=0;c<p.clause_count;++c){bool satisfied=false;
   for(std::size_t i=0;i<p.clauses[c].size;++i)
    if(get(p.clauses[c].literals[i])==Truth::True)satisfied=true;
   if(!satisfied)return false;
  }
  return true;
 }
 if(branch.role!=Role::Negative||branch.candidate<0
    ||static_cast<std::size_t>(branch.candidate)>=p.clause_count)return false;
 const auto&clause=p.clauses[static_cast<std::size_t>(branch.candidate)];
 for(std::size_t i=0;i<clause.size;++i)if(get(clause.literals[i])!=Truth::False)return false;
 return true;
}
// Only guided opt-in fork children assign this POD. Parent/unguided/default0
// never activate it; no public/native object layout or shared IPC changes.
struct ChildAssignment {Plan plan{};Branch branch{};bool active=false,installed=false;};
inline ChildAssignment& childAssignment()noexcept {
 static ChildAssignment state;return state;
}
inline bool activate(const Plan&p,Branch branch)noexcept {
 if(!p.valid||(branch.role!=Role::JointPositive&&branch.role!=Role::Negative)
    ||p.slot(branch.candidate,branch.role==Role::Negative)>=p.branchCount())return false;
 auto&state=childAssignment();state.plan=p;state.branch=branch;state.active=true;state.installed=false;return true;
}
static_assert(std::is_trivially_copyable<Plan>::value);
static_assert(std::is_trivially_copyable<ChildAssignment>::value);
}
#endif
