// Experimental native-state guidance; the underlying cvc5 portfolio is retained.
#include "prop/cadical/steer_hook.h"
#include "prop/cadical/native_lemma_scope.h"
#include "prop/cadical/steer_clause_parser.h"
#include "prop/cadical/accepted_candidate_budget.h"
#include "prop/cadical/cdclt_propagator.h"
#include "llm_client.h"
#include "prop/cadical/async_fork.h"
#include "prop/cadical/llm_ipc.h"
#include "prop/cadical/stall_config.h"
#include "prop/cadical/steer_async_api.h"
#include "prop/cadical/native_attribution_clock.h"
#include "prop/cadical/verified_lemma_observe.h"
#include <string_view>
#include "prop/cadical/frontend_identity.h"
#include "prop/cadical/stage_budget.h"
#include "prop/cadical/sparse_lia_gate.h"
#include "prop/cadical/sparse_lia_config.h"
#include "prop/cadical/sparse_lia_interval_config.h"
#include "prop/cadical/bv_high_conflict_config.h"
#include "prop/cadical/nia_request_scope.h"
#include "prop/cadical/postclaim_observation.h"
#include "prop/cadical/lazy_observation.h"
#include "prop/cadical/bounded_stage_telemetry.h"
#include "prop/cadical/host_feature_config.h"
#include "prop/cadical/sparse_nia_candidate.h"
#include "prop/cadical/lra_coarse_config.h"
#include "prop/cadical/query_call_floor.h"
#include "prop/cadical/timeout_probe.h"
#include "prop/cadical/query_risk_native.h"
#include "prop/cadical/time_only_control.h"
#include "prop/cadical/joint_cover_host.h"
#include "prop/guided_verification_budget.h"
#include <dirent.h>
#include <array>
#include <type_traits>
#include <set>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <iomanip>
#include <fstream>
#include <new>
#include <sstream>
#include <thread>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace cvc5::internal::prop::steer {
namespace {
uint64_t nowNs() {
  timespec t{};clock_gettime(CLOCK_MONOTONIC,&t);
  return uint64_t(t.tv_sec)*1000000000ULL+t.tv_nsec;
}
// Input-logic metadata is supplied by the pinned launcher/manifest after it
// verifies the original SMT-LIB set-logic. It is never inferred from a lowered
// stage. Missing/invalid metadata disables only the new sparse OR channel.
std::string inputLogicMetadata() {
  const char* value=std::getenv("CVC5_STEER_INPUT_LOGIC");
  if(!value||!*value)return "missing";
  for(const char* allowed:{"QF_LIA","QF_LRA","QF_NIA","QF_BV"})
    if(!std::strcmp(value,allowed))return value;
  return "invalid";
}
const std::string sparseInputLogic=inputLogicMetadata();
const bool sparseOriginalLia=sparseInputLogic=="QF_LIA";
struct Shared { std::atomic<int> attempted{0};std::atomic<int> shadowTriggered{0};uint64_t start=0;pid_t owner=0;int originalStderr=-1;bool launcherClock=false; };
const ::steersmt::GateSettings gateSettings=::steersmt::loadGateSettings(
    [](const char* key){return std::getenv(key);});
// Ordinary OFF returns the default value without parsing new environment keys.
// Only enabled/shadow initialization consumes this immutable per-process config.
const ::steersmt::SparseLiaSettings sparseSettings=[] {
  const char* e=std::getenv("CVC5_LLM_ENABLE");
  const char* mode=std::getenv("CVC5_STEER_MODE");
  if((!e||std::strcmp(e,"1"))&&(!mode||std::strcmp(mode,"shadow")))
    return ::steersmt::SparseLiaSettings{};
  return ::steersmt::loadSparseLiaSettings(
      [](const char* key){return std::getenv(key);});
}();
static_assert(std::atomic<int>::is_always_lock_free,"process shared CAS required");
double queryBudgetSeconds();
Shared* initialize() {
  const char* e=std::getenv("CVC5_LLM_ENABLE");
  const char* mode=std::getenv("CVC5_STEER_MODE");
  if((!e||std::strcmp(e,"1"))&&(!mode||std::strcmp(mode,"shadow"))&&!::steersmt::nativerisk::configured())return nullptr;
  // V31 settings are immutable, opt-in, and ignored by ordinary OFF above.
  if(!::steersmt::jointcover::settings().valid) {
    std::fputs("[steersmt] CONFIG_REJECTED joint_cover_invalid key=CVC5_STEER_JOINT_COVER api_calls=0\n",stderr);
    return nullptr;
  }
  if(::steersmt::jointcover::enabled())
    std::fputs("[steersmt-joint-cover-config] {\"schema_version\":\"joint_cover_config_v31\",\"enabled\":true,\"max_clauses\":3,\"max_literals_per_clause\":4,\"max_branches\":5,\"UNSAT_rule\":\"unguided_or_joint_and_all_negatives\",\"same_global_CAS\":true,\"gates_snapshot_and_native_affinity_unchanged\":true}\n",stderr);
  {
    boundedstage::ScopedEnvironment environment;
    const auto& control=::steersmt::timecontrol::settings();
    if(!control.valid) {
      std::fputs("[steersmt] CONFIG_REJECTED time_only_control_invalid api_calls=0\n",stderr);
      return nullptr;
    }
    if(control.enabled) {
      boundedstage::Writer<1536> out;
      out.literal("[steersmt-time-only-config] {\"schema_version\":\"time_only_control_config_v29\",\"enabled\":true,\"gate_channel\":\"time_only_control\",\"cutoff_s\":").real(control.at.seconds)
        .literal(",\"cutoff_ns\":");
      if(control.at.beyond_nanosecond_range)out.literal("null");else out.unsignedInteger(control.at.nanoseconds);
      out.literal(",\"clock\":\"CLOCK_MONOTONIC\",\"origin\":\"shared_whole_query_start\",\"replaces_legacy_request_eligibility\":true,\"legacy_sampling_retained\":true,\"global_remaining_min_s\":90,\"effective_remaining_min_s\":90,\"requires_native_safe_and_existing_atoms\":true,\"same_global_CAS\":true,\"pool_retry_min_ns\":250000000,\"timeout_predictor\":false}");
      (void)out.writeLine(STDERR_FILENO);
    }
  }
  {
    boundedstage::ScopedEnvironment environment;
    const auto& probe=::steersmt::timeoutprobe::settings();
    if(!probe.valid) {
      std::fputs("[steersmt] CONFIG_REJECTED timeout_prediction_probe_requires_shadow key=CVC5_STEER_TIMEOUT_PREDICTION_PROBE api_calls=0\n",stderr);
      return nullptr;
    }
    if(probe.enabled) {
      std::fputs("[steersmt-timeout-probe-config] {\"schema_version\":\"query_timeout_probe_config_v1\",\"enabled\":true,\"mode\":\"shadow\",\"nominal_period_ns\":1000000000,\"expensive_gate_sampling\":false,\"api_calls\":0,\"mapped_atom_scan\":false,\"trail_scan\":false}\n",stderr);
    }
  }
  {
    boundedstage::ScopedEnvironment environment;
    const auto& floor=::steersmt::queryfloor::settings();
    if(!floor.valid) {
      std::fputs("[steersmt] CONFIG_REJECTED query_call_floor_invalid key=CVC5_STEER_MIN_QUERY_CALL_S api_calls=0\n",stderr);
      return nullptr;
    }
    if(floor.explicit_environment) {
      boundedstage::Writer<1024> out;
      out.literal("[steersmt-query-call-floor-config] {\"schema_version\":\"query_call_floor_v26\",\"valid\":true,\"explicit_environment\":true,\"minimum_query_call_s\":").real(floor.seconds)
        .literal(",\"minimum_query_call_ns\":");
      if(floor.beyond_nanosecond_range)out.literal("null");else out.unsignedInteger(floor.nanoseconds);
      out.literal(",\"beyond_nanosecond_range\":").bytes(floor.beyond_nanosecond_range?"true":"false",floor.beyond_nanosecond_range?4:5)
        .literal(",\"clock\":\"CLOCK_MONOTONIC\",\"origin\":\"shared_whole_query_start\",\"scope\":\"whole_query_all_native_frontends\",\"progress_windows_unchanged\":true,\"global_CAS_unchanged\":true}");
      (void)out.writeLine(STDERR_FILENO);
    }
  }
  const auto& liaInterval=::steersmt::liainterval::settings();
  if(!liaInterval.valid) {
    std::fputs("[steersmt] CONFIG_REJECTED sparse_lia_interval_conflict_invalid key=CVC5_STEER_SPARSE_LIA_MAX_CONFLICT_DELTA api_calls=0\n",stderr);
    return nullptr;
  }
  const auto& lraCoarse=::steersmt::lracoarsehost::settings();
  if(!lraCoarse.late_profile_valid) {
    std::fputs("[steersmt] CONFIG_REJECTED lra_late40_profile_invalid key=CVC5_STEER_LRA_LATE40_PROFILE api_calls=0\n",stderr);
    return nullptr;
  }
  if(!lraCoarse.valid) {
    std::fputs("[steersmt] CONFIG_REJECTED lra_coarse_flag_invalid key=CVC5_STEER_LRA_COARSE_WINDOWS api_calls=0\n",stderr);
    return nullptr;
  }
  if(!::steersmt::lracoarsehost::lateProfileRequirements(lraCoarse,
       sparseInputLogic.c_str(),::steersmt::queryfloor::settings())) {
    std::fputs("[steersmt] CONFIG_REJECTED lra_late40_requires_original_LRA_coarse1_explicit_floor300 key=CVC5_STEER_LRA_LATE40_PROFILE api_calls=0\n",stderr);
    return nullptr;
  }
  if(lraCoarse.enabled&&sparseInputLogic=="QF_LRA"
      &&(!gateSettings.valid||!::steersmt::lracoarsehost::compatibleLegacy(gateSettings.config))) {
    std::fputs("[steersmt] CONFIG_REJECTED lra_coarse_fixed_legacy_config_mismatch key=CVC5_STEER_LRA_COARSE_WINDOWS api_calls=0\n",stderr);
    return nullptr;
  }
  if(lraCoarse.enabled) {
    if(lraCoarse.late_profile) {
      const auto profile=::steersmt::lracoarse::parameters(
          ::steersmt::lracoarsehost::selectedProfile(lraCoarse));
      const auto& floor=::steersmt::queryfloor::settings();
      boundedstage::Writer<3072> out;
      out.literal("[steersmt-lra-coarse-config] {\"schema_version\":\"lra_coarse_late40_profile_config_v27\",\"method_state\":\"UNMEASURED_HOST_INTEGRATION\",\"valid\":true,\"lra_coarse_windows\":true,\"default\":false,\"input_logic\":\"QF_LRA\",\"enabled\":true,\"profile\":\"late40_v27\",\"profile_flag\":1,\"supported_frontend\":\"minisat_cdclt\",\"supported_native_logics\":[\"QF_LRA\",\"QF_LIRA\"],\"window_s\":")
        .unsignedInteger(profile.window_ns/1000000000ULL)
        .literal(",\"warmup_s\":120,\"history_admission_s\":58,\"min_reference_conflicts\":").unsignedInteger(profile.reference_conflicts)
        .literal(",\"conflict_rate_ratio\":").real(profile.rate_ratio)
        .literal(",\"decision_rate_ratio\":").real(profile.rate_ratio)
        .literal(",\"repeated_trail_fraction\":0.8,\"min_trail_samples\":8,\"min_effective_remaining_s\":90,\"intervals\":3,\"require_actual_cpu_and_wall\":true,\"safe_endpoints_only\":true,\"interpolation\":false,\"legacy_precedence\":true,\"same_global_cas\":true,\"max_gap_is_diagnostic_only\":true,\"history_policy\":\"full_identity_safe_endpoints_valid_unsafe_continuity\",\"legacy_window_s\":20,\"legacy_warmup_s\":120,\"legacy_min_reference_conflicts\":32,\"legacy_conflict_rate_ratio\":0.25,\"legacy_decision_rate_ratio\":0.25,\"query_call_floor_s\":")
        .real(floor.seconds).literal(",\"query_call_floor_ns\":").unsignedInteger(floor.nanoseconds)
        .literal(",\"floor_explicit\":true,\"signal_may_precede_call_floor\":true}");
      (void)out.writeLine(STDERR_FILENO);
    } else {
    boundedstage::Writer<2048> out;
    out.literal("[steersmt-lra-coarse-config] {\"schema_version\":\"lra_coarse_actual_endpoint_config_v23\",\"method_state\":\"UNMEASURED_HOST_INTEGRATION\",\"valid\":true,\"lra_coarse_windows\":true,\"default\":false,\"input_logic\":")
      .quoted(sparseInputLogic.c_str()).literal(",\"applicable_original_logic\":\"QF_LRA\",\"enabled\":")
      .bytes(sparseInputLogic=="QF_LRA"?"true":"false",sparseInputLogic=="QF_LRA"?4:5)
      .literal(",\"supported_frontend\":\"minisat_cdclt\",\"supported_native_logics\":[\"QF_LRA\",\"QF_LIRA\"],\"window_s\":20,\"warmup_s\":120,\"min_reference_conflicts\":32,\"conflict_rate_ratio\":0.25,\"decision_rate_ratio\":0.25,\"repeated_trail_fraction\":0.8,\"min_trail_samples\":8,\"min_effective_remaining_s\":90,\"intervals\":3,\"require_actual_cpu_and_wall\":true,\"safe_endpoints_only\":true,\"interpolation\":false,\"legacy_precedence\":true,\"same_global_cas\":true,\"history_policy\":\"full_identity_safe_endpoints_valid_unsafe_continuity\"}");
    (void)out.writeLine(STDERR_FILENO);
    }
  }
  const auto& features=::steersmt::hostfeatures::settings();
  if(!features.valid) {
    std::fprintf(stderr,"[steersmt] CONFIG_REJECTED host_feature_flag_invalid key=%s api_calls=0\n",features.error_key);
    return nullptr;
  }
  if(features.sparse_nia||features.focus_snapshot) {
    boundedstage::Writer<1024> out;
    out.literal("[steersmt-host-features] {\"schema_version\":\"host_features_v20\",\"method_state\":\"UNMEASURED\",\"sparse_nia\":")
      .bytes(features.sparse_nia?"true":"false",features.sparse_nia?4:5).literal(",\"focus_snapshot\":")
      .bytes(features.focus_snapshot?"true":"false",features.focus_snapshot?4:5)
      .literal(",\"sparse_nia_warmup_s\":300,\"max_interval_conflict_delta\":4,\"min_interval_decision_delta\":10000,\"intervals\":2,\"min_interval_cpu_ns\":10000000000,\"min_interval_wall_ns\":10000000000,\"max_sample_gap_ns\":2000000000,\"min_cpu_wall_fraction\":0.5,\"min_effective_remaining_s\":90,\"legacy_precedence\":true,\"sparse_nia_no_eager_fallback\":true,\"same_global_cas\":true}");
    (void)out.writeLine(STDERR_FILENO);
  }
  if(liaInterval.environment_override) {
    boundedstage::Writer<1024> out;
    out.literal("[steersmt-lia-interval-config] {\"schema_version\":\"sparse_lia_interval_conflict_parameter_v22\",\"valid\":true,\"configuration_status\":\"EXPLICIT_ENVIRONMENT\",\"max_interval_conflict_delta\":")
      .unsignedInteger(liaInterval.max_interval_conflict_delta)
      .literal(",\"parameter_range\":[1,4],\"default\":1,\"input_logic\":").quoted(sparseInputLogic.c_str())
      .literal(",\"enabled\":").bytes(sparseOriginalLia&&gateSettings.valid&&sparseSettings.valid?"true":"false",sparseOriginalLia&&gateSettings.valid&&sparseSettings.valid?4:5)
      .literal(",\"legacy_precedence\":true,\"shared_one_shot_claim\":true,\"intervals\":2,\"min_interval_cpu_s\":10,\"min_interval_wall_s\":10,\"min_effective_remaining_s\":90,\"history_policy\":\"safe_anchors_preserve_valid_unsafe_v1\"}");
    (void)out.writeLine(STDERR_FILENO);
  }
  const std::string configLine="[steersmt-config] "+::steersmt::gateSettingsJson(gateSettings)+"\n";
  (void)write(STDERR_FILENO,configLine.data(),configLine.size());
  const std::string sparseConfig="[steersmt-sparse-config] "
      +::steersmt::sparseLiaSettingsJson(sparseSettings,sparseInputLogic,gateSettings.valid,
          liaInterval.max_interval_conflict_delta)+"\n";
  (void)write(STDERR_FILENO,sparseConfig.data(),sparseConfig.size());
  const auto& bvHighConflict=::steersmt::bvhighconflict::settings();
  const std::string bvHighConflictConfig="[steersmt-bv-churn-config] "
      +::steersmt::bvhighconflict::settingsJson(bvHighConflict,gateSettings.config.warmup_s,
          gateSettings.valid&&sparseSettings.valid)+"\n";
  (void)write(STDERR_FILENO,bvHighConflictConfig.data(),bvHighConflictConfig.size());
  const auto& niaRequestScope=::steersmt::niascope::settings();
  const std::string niaRequestScopeConfig="[steersmt-nia-scope-config] "
      +::steersmt::niascope::settingsJson(niaRequestScope,
          gateSettings.valid&&sparseSettings.valid&&bvHighConflict.valid)+"\n";
  (void)write(STDERR_FILENO,niaRequestScopeConfig.data(),niaRequestScopeConfig.size());
  if(!gateSettings.valid) {
    std::fputs("[steersmt] CONFIG_REJECTED dynamic_gate_invalid api_calls=0\n",stderr);
    return nullptr;
  }
  if(!sparseSettings.valid) {
    std::fputs("[steersmt] CONFIG_REJECTED sparse_lia_parameter_invalid api_calls=0\n",stderr);
    return nullptr;
  }
  if(!bvHighConflict.valid) {
    std::fputs("[steersmt] CONFIG_REJECTED bv_high_conflict_flag_invalid api_calls=0\n",stderr);
    return nullptr;
  }
  if(!niaRequestScope.valid) {
    std::fputs("[steersmt] CONFIG_REJECTED nia_request_scope_invalid api_calls=0\n",stderr);
    return nullptr;
  }
  void* mem=mmap(nullptr,sizeof(Shared),PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);
  if(mem==MAP_FAILED){std::fputs("[steersmt] shared guard allocation failed\n",stderr);return nullptr;}
  auto* state=new(mem)Shared;
  state->owner=getpid();state->originalStderr=dup(STDERR_FILENO);
  state->start=nowNs();
  if(const char* s=std::getenv("STEERSMT_RUN_START_NS")) {
    char* end=nullptr;uint64_t n=std::strtoull(s,&end,10);
    if(end&&!*end&&n>0&&n<=state->start){state->start=n;state->launcherClock=true;}
  }
  if(::steersmt::nativerisk::configured())
    ::steersmt::nativerisk::runtime().initialize(state->start,state->originalStderr,sparseInputLogic.c_str(),queryBudgetSeconds());
  return state;
}
Shared* const state=initialize();
::steersmt::NativeStageBudget nativeStageBudget;
bool splitChild=false;
bool loggedBacktrack=false;
// One object per OS process, never one resumable history per propagator.
::steersmt::SparseLiaGate sparseLiaGate(sparseSettings.config);
pid_t sparseLiaOwner=0;
uint64_t sparseEventSequence=0;
using SparseIdentity=std::tuple<uintptr_t,uint64_t,int64_t,std::string>;
std::optional<SparseIdentity> sparseCurrentIdentity;
void emitSparseTransition(const char* reason,uint64_t timestamp,
                          const std::optional<SparseIdentity>& identity,
                          const char* identityRole) {
  nlohmann::json event={{"schema_version","sparse_lia_transition_v1"},
    {"pid",getpid()},{"monotonic_ns",timestamp},
    {"sparse_event_sequence",++sparseEventSequence},{"action","invalidate"},
    {"reason",reason},{"identity_role",identityRole},
    {"context",nullptr},{"epoch",nullptr},{"strategy_id",nullptr},
    {"stage_budget_kind",nullptr}};
  if(identity) {
    event["context"]=std::get<0>(*identity);event["epoch"]=std::get<1>(*identity);
    if(std::get<2>(*identity)>=0)event["strategy_id"]=std::get<2>(*identity);
    event["stage_budget_kind"]=std::get<3>(*identity);
  }
  emitEvent("[steersmt-sparse-transition] "+event.dump());
}
void ensureSparseProcess(uint64_t timestamp) {
  if(sparseLiaOwner!=getpid()) {
    const auto inherited=sparseCurrentIdentity;
    sparseLiaGate.clear();sparseCurrentIdentity.reset();sparseLiaOwner=getpid();
    sparseEventSequence=0;
    emitSparseTransition("process_identity_changed",timestamp,inherited,"discarded_inherited");
  }
}
void emit(const std::string& text) {
  std::string line=text+'\n';size_t off=0;
  while(off<line.size()) {ssize_t n=write(STDERR_FILENO,line.data()+off,line.size()-off);if(n<0&&errno==EINTR)continue;if(n<=0)break;off+=size_t(n);}
}
const char* env(const char* key,const char* fallback="") {
  const char* s=std::getenv(key);return s?s:fallback;
}
void observeSparseIdentity(const void* context,uint64_t epoch,
                           const std::string& nativeLogic,
                           const StageBudgetSnapshot& budget,uint64_t timestamp) {
  if(sparseInputLogic!="QF_LIA")return;
  ensureSparseProcess(timestamp);
  if(nativeLogic!="QF_LIA") {
    if(sparseCurrentIdentity)
      emitSparseTransition("left_native_LIA",timestamp,sparseCurrentIdentity,"discarded_previous");
    sparseLiaGate.invalidate(getpid());sparseCurrentIdentity.reset();return;
  }
  const SparseIdentity identity{reinterpret_cast<uintptr_t>(context),epoch,
                                budget.strategy_id,budget.stage_kind};
  if(!sparseCurrentIdentity||*sparseCurrentIdentity!=identity) {
    sparseLiaGate.invalidate(getpid());
    emitSparseTransition("frontend_context_epoch_or_stage_changed_before_sample",
                         timestamp,identity,"entering");
  }
  sparseCurrentIdentity=identity;
}
std::string sparseEvidence(const ::steersmt::SparseLiaDecision& result) {
  nlohmann::json out={{"applicable",result.applicable},{"eligible",result.eligible},
                      {"reasons",result.reasons}};
  if(result.eligible) {
    out["intervals"]=nlohmann::json::array();
    for(const auto& interval:result.intervals) {
      out["intervals"].push_back({{"from_monotonic_ns",interval.from.monotonic_ns},
        {"to_monotonic_ns",interval.to.monotonic_ns},
        {"actual_cpu_delta_s",interval.actual_cpu_delta_s},
        {"actual_wall_delta_s",interval.actual_wall_delta_s},
        {"actual_conflict_delta",interval.actual_conflict_delta},
        {"actual_decision_delta",interval.actual_decision_delta}});
    }
  }
  return out.dump();
}
double queryBudgetSeconds() {
  const char* raw=env("STEERSMT_QUERY_BUDGET_SEC","600");
  char* end=nullptr;const double value=std::strtod(raw,&end);
  return end&&!*end&&std::isfinite(value)&&value>0?value:0;
}
std::string json(const std::string& s) {
  std::string o="\"";for(unsigned char c:s) {
    if(c=='"'||c=='\\'){o+='\\';o+=char(c);}
    else if(c>=32&&c<127)o+=char(c);
  }return o+'"';
}
void metrics(double latency,const z3llm::LLMResponse& response,const std::string& winner,unsigned calls=1,size_t rejected=0) {
  std::ostringstream line;
  line<<"[steersmt-metrics] {\"api_attempt_count\":"<<calls<<",\"api_latency_s_total\":"<<latency
    <<",\"prompt_tokens\":"<<response.promptTokens<<",\"completion_tokens\":"<<response.completionTokens
    <<",\"usage_known\":"<<((calls==0||response.usageKnown)?"true":"false")
    <<",\"api_error\":"<<(response.apiError?"true":"false")<<",\"response_valid\":"<<(response.valid?"true":"false")<<",\"rejected_candidates\":"<<rejected
    <<",\"response_model\":"<<json(response.responseModel)<<",\"fork_winner\":"<<json(winner)<<"}";
  emit(line.str());
}
struct Child {
  pid_t pid=-1;
  int fd=-1;
  int candidate=-1;
  bool negative=false;
  bool done=false;
  std::string verdict;
  std::optional<::steersmt::lemmahandoff::GuidedProofAuthority> authority;
  ::steersmt::guided_budget::Window verifyWindow;
};
std::string readVerdict(int fd) {
  char buf[4096];std::string all;off_t off=0;
  while(all.size()<1048576) {ssize_t n=pread(fd,buf,sizeof(buf),off);if(n<=0)break;all.append(buf,n);off+=n;}
  std::istringstream in(all);std::string line, verdict;
  unsigned count=0;
  while(std::getline(in,line))if(line=="sat"||line=="unsat"||line=="unknown"){verdict=line;++count;}
  if(count!=1)return {};
  return verdict;
}
void cleanup(std::vector<Child>& children) {
  for(auto& c:children)if(!c.done)kill(c.pid,SIGKILL);
  for(auto& c:children){if(!c.done){int s;while(waitpid(c.pid,&s,0)<0&&errno==EINTR){}}close(c.fd);}
}
void reportGuidedVerificationCancellation(const Child& child, int signalError) noexcept {
  char line[192];
  const int size=std::snprintf(line,sizeof(line),
      "[steersmt-guided-verify-budget] CANCEL backend=cadical_cdclt candidate=%d negative=%d signal_sent=%d signal_errno=%d\n",
      child.candidate,int(child.negative),int(signalError==0),signalError);
  if(size<=0 || size>=int(sizeof(line)))return;
  size_t off=0;
  while(off<size_t(size)) {
    const ssize_t n=write(STDERR_FILENO,line+off,size_t(size)-off);
    if(n<0&&errno==EINTR)continue;
    if(n<=0)break;
    off+=size_t(n);
  }
}
// The opt-in modes require one thread and exclusive reaping of forked children.
bool jointForkSafe() {
  struct sigaction action{};
  if(sigaction(SIGCHLD,nullptr,&action)!=0||action.sa_handler==SIG_IGN||(action.sa_flags&SA_NOCLDWAIT))return false;
  DIR* directory=opendir("/proc/self/task");if(!directory)return false;
  unsigned count=0;while(auto* entry=readdir(directory))if(entry->d_name[0]!='.')++count;
  closedir(directory);return count==1;
}
struct JointSignalMask {
  sigset_t previous{};bool valid=false;
  JointSignalMask(){if(!jointForkSafe())return;sigset_t blocked;sigemptyset(&blocked);sigaddset(&blocked,SIGCHLD);valid=sigprocmask(SIG_BLOCK,&blocked,&previous)==0;}
  ~JointSignalMask(){if(valid)sigprocmask(SIG_SETMASK,&previous,nullptr);}
};
struct JointChildrenOwner {
  std::vector<Child>& children;pid_t owner;
  JointChildrenOwner(std::vector<Child>&c,pid_t p):children(c),owner(p){}
  JointChildrenOwner(const JointChildrenOwner&)=delete;
  JointChildrenOwner& operator=(const JointChildrenOwner&)=delete;
  ~JointChildrenOwner(){if(getpid()==owner)cleanup(children);}
};
[[noreturn]] void rejectJointChild(const char*reason) {
  emit(std::string("[steersmt] JOINT_COVER_REJECT reason=")+reason+" unconstrained_resume=0");
  std::cout<<"unknown"<<std::endl;_exit(1);
}

}

bool asyncEnabled(){return state&&!std::strcmp(env("CVC5_STEER_MODE"),"async")
    &&(!::steersmt::nativerisk::configured()||!::steersmt::nativerisk::runtime().collecting());}
bool offlineStub(){return !std::strcmp(env("CVC5_STEER_OFFLINE_STUB"),"1");}
bool requestClaimed(){return !state||state->attempted.load(std::memory_order_relaxed);}
bool timeOnlyControlEnabled(){return !timeoutRiskConfigured()&&state&&::steersmt::timecontrol::settings().enabled;}
bool timeOnlyControlClockReached(uint64_t monotonicNow){
  return timeOnlyControlEnabled()&&::steersmt::timecontrol::elapsedAllows(
      ::steersmt::timecontrol::settings(),state->start,monotonicNow);
}
bool timeOnlyControlDue(uint64_t monotonicNow){
  if(!timeOnlyControlClockReached(monotonicNow))return false;
  boundedstage::ScopedEnvironment environment;
  const auto budget=stageBudgetSnapshot();
  return ::steersmt::timecontrol::budgetAllows(budget.global_remaining_s,budget.effective_remaining_s);
}
namespace { uint64_t timeOnlyOwner=0;bool timeOnlyShadowRecorded=false,timeOnlyReadyReported=false;
void ensureTimeOnlyOwner(){const uint64_t pid=getpid();if(timeOnlyOwner!=pid){timeOnlyOwner=pid;timeOnlyShadowRecorded=false;timeOnlyReadyReported=false;}} }
bool timeOnlyControlShadowRecorded(){if(!timeOnlyControlEnabled())return false;ensureTimeOnlyOwner();return timeOnlyShadowRecorded;}
bool queryCallFloorEnabled() {
  return state&&::steersmt::queryfloor::settings().enabled();
}
bool queryCallFloorAllows(uint64_t monotonicNow) {
  if(!state)return false;
  const auto& floor=::steersmt::queryfloor::settings();
  if(!floor.enabled())return true;
  // Diagnostic counters are local to each real native process. They count
  // actual admission checks (including defensive CAS checks), never samples
  // or API attempts. At most first-defer and first-allow records are emitted.
  static uint64_t owner=0,checks=0,deferred=0;
  static bool deferReported=false,allowReported=false,counterSaturated=false;
  const uint64_t pid=getpid();
  if(owner!=pid){owner=pid;checks=0;deferred=0;deferReported=false;allowReported=false;counterSaturated=false;}
  if(checks<std::numeric_limits<uint64_t>::max())++checks;else counterSaturated=true;
  const bool allowed=::steersmt::queryfloor::allows(floor,state->start,monotonicNow);
  if(!allowed){if(deferred<std::numeric_limits<uint64_t>::max())++deferred;else counterSaturated=true;}
  bool report=false;
  if(!allowed&&!deferReported){deferReported=true;report=true;}
  if(allowed&&!allowReported){allowReported=true;report=true;}
  if(report) {
    boundedstage::ScopedEnvironment environment;
    boundedstage::Writer<1536> out;
    out.literal("[steersmt-query-call-floor] {\"schema_version\":\"query_call_floor_admission_v26\",\"pid\":").unsignedInteger(pid)
      .literal(",\"event\":").quoted(allowed?"first_allowed":"first_deferred")
      .literal(",\"query_start_ns\":").unsignedInteger(state->start)
      .literal(",\"monotonic_ns\":").unsignedInteger(monotonicNow)
      .literal(",\"query_elapsed_ns\":");
    if(monotonicNow>=state->start)out.unsignedInteger(monotonicNow-state->start);else out.literal("null");
    out.literal(",\"minimum_query_call_s\":").real(floor.seconds)
      .literal(",\"check_count_at_event\":").unsignedInteger(checks)
      .literal(",\"deferred_check_count_at_event\":").unsignedInteger(deferred)
      .literal(",\"counter_saturated\":").bytes(counterSaturated?"true":"false",counterSaturated?4:5)
      .literal(",\"counter_scope\":\"actual_floor_checks_in_this_PID\",\"not_API_or_sample_count\":true,\"scope\":\"whole_query\",\"clock\":\"CLOCK_MONOTONIC\"}");
    (void)out.writeLine(telemetryFd());
  }
  return allowed;
}
namespace { bool offlineRequestScopeAllowed(); bool productionRequestScopeAllowed(); bool timeoutRiskFinalAdmission(uint64_t); }
bool tryClaimRequest(){
  if(!asyncEnabled())return false;
  if(!productionRequestScopeAllowed())return false;
  if(offlineStub()&&!offlineRequestScopeAllowed())return false;
  if(queryCallFloorEnabled()&&!queryCallFloorAllows(nowNs()))return false;
  if(timeOnlyControlEnabled()&&!timeOnlyControlDue(nowNs()))return false;
  if(timeoutRiskConfigured()&&!timeoutRiskFinalAdmission(nowNs()))return false;
  int expected=0;return state->attempted.compare_exchange_strong(expected,1);
}
uint64_t queryStartNs(){return state?state->start:0;}
double globalBudgetSeconds(){return queryBudgetSeconds();}
StageBudgetSnapshot stageBudgetSnapshot(){return nativeStageBudget.snapshot(queryStartNs(),queryBudgetSeconds(),nowNs());}
double effectiveRemainingSeconds(){return stageBudgetSnapshot().effective_remaining_s;}
namespace {
::steersmt::ProcessFrontendHistory activeFrontend;
bool productionRequestScopeAllowed() {
  const bool current=activeFrontend.pid==uint64_t(getpid());
  const ::steersmt::niascope::Identity identity{uint64_t(getpid()),
    current?reinterpret_cast<uintptr_t>(activeFrontend.context):0,
    activeFrontend.epoch,activeFrontend.generation,
    ::steersmt::niascope::canonicalFrontend(current?activeFrontend.name:"unknown")};
  return ::steersmt::niascope::allowRequest(identity,[](const std::string& event){emitEvent(event);});
}

bool offlineRequestScopeAllowed() {
  // Test selection never changes a native strategy or synthesizes a verdict.
  const char* frontend=env("CVC5_STEER_STUB_REQUEST_FRONTEND");
  if(*frontend && std::strcmp(frontend,"eager_bv"))return false;
  if(*frontend && activeFrontend.name!=frontend)return false;
  const char* strategy=env("CVC5_STEER_STUB_REQUEST_STRATEGY");
  if(*strategy){
    char* end=nullptr;errno=0;const long value=std::strtol(strategy,&end,10);
    if(errno||!end||*end||value<0||value>1024||value!=stageBudgetSnapshot().strategy_id)return false;
  }
  return true;
}
void resetSparseNiaHistory();
void invalidateLraCoarseHistory();
void clearFrontendHistory(const char* reason,uint64_t timestamp) {
  if(sparseNiaEnabled())resetSparseNiaHistory();
  if(lraCoarseEnabled())invalidateLraCoarseHistory();
  const pid_t pid=getpid();
  if(timeoutRiskConfigured())::steersmt::nativerisk::runtime().invalidate(timestamp);
  activeFrontend.invalidate(pid);
  sparseLiaGate.clear();sparseCurrentIdentity.reset();
  nlohmann::json line={{"schema_version","cvc5_frontend_identity_v1"},{"pid",pid},
    {"sequence",activeFrontend.sequence},{"generation",activeFrontend.generation},
    {"monotonic_ns",timestamp},{"event","invalidate"},{"reason",reason}};
  emitEvent("[steersmt-history] "+line.dump());
}
}
namespace {
// Only a real feature-enabled observation constructs the fixed-size POD history.
struct SparseNiaHostState {
  ::steersmt::sparse_nia::Candidate gate;
  uint64_t sequence=0,owner=0;
};
bool sparseNiaStateConstructed=false;
SparseNiaHostState& sparseNiaState() {
  static SparseNiaHostState value;
  sparseNiaStateConstructed=true;
  return value;
}
void resetSparseNiaHistory() {
  if(::steersmt::hostfeatures::settings().sparse_nia&&sparseNiaStateConstructed)
    sparseNiaState().gate.resetForNewQuery();
}
::steersmt::sparse_nia::Logic sparseNiaLogic(const char* logic) {
  using L=::steersmt::sparse_nia::Logic;
  if(!std::strcmp(logic,"QF_NIA"))return L::QfNia;
  if(!std::strcmp(logic,"QF_UFNIA"))return L::QfUfNia;
  return L::Other;
}
::steersmt::sparse_nia::StageKind sparseNiaStageKind(const std::string& kind) {
  using K=::steersmt::sparse_nia::StageKind;
  if(kind=="finite")return K::Finite;
  if(kind=="unbounded")return K::Unbounded;
  return K::Unknown;
}
}
bool sparseNiaEnabled() {
  if(!state)return false;
  const auto& f=::steersmt::hostfeatures::settings();
  return f.valid&&f.sparse_nia;
}
bool focusSnapshotEnabled() {
  if(!state)return false;
  const auto& f=::steersmt::hostfeatures::settings();
  return f.valid&&f.focus_snapshot;
}
bool observeSparseNiaNative(const ::steersmt::SearchSample& sample,
    const char* frontend,const char* nativeLogic,const void* context,
    uint64_t epoch,uint64_t generation,bool admitted,bool nativeActive,bool safe,
    uint64_t usableAtoms,const StageBudgetSnapshot& budget,double queryElapsed,
    bool priorEligible) {
  if(!sparseNiaEnabled())return false;
  namespace nia=::steersmt::sparse_nia;
  auto& history=sparseNiaState();const uint64_t pid=getpid();
  if(history.owner!=pid){history.owner=pid;history.sequence=0;}
  nia::Observation o;
  o.identity.pid=pid;o.identity.context=reinterpret_cast<uintptr_t>(context);
  o.identity.epoch=epoch;o.identity.generation=generation;
  o.identity.frontend=!std::strcmp(frontend,"minisat_cdclt")?nia::Frontend::MiniSatSmt
      :!std::strcmp(frontend,"cadical_cdclt")?nia::Frontend::CaDiCaLSmt:nia::Frontend::Unknown;
  o.identity.strategy_id=budget.strategy_id;o.identity.stage_kind=sparseNiaStageKind(budget.stage_kind);
  o.original_logic=sparseInputLogic=="QF_NIA"?nia::Logic::QfNia:nia::Logic::Other;
  o.native_logic=sparseNiaLogic(nativeLogic);o.wall_ns=sample.monotonic_ns;
  o.cpu_ns=sample.process_cpu_ns;o.conflicts=sample.conflicts;o.decisions=sample.decisions;
  o.query_elapsed_s=queryElapsed;o.global_remaining_s=budget.global_remaining_s;
  o.effective_remaining_s=budget.effective_remaining_s;o.stage_remaining_s=budget.stage_remaining_s;
  o.usable_atoms=usableAtoms;o.sequence=++history.sequence;o.admitted=admitted;
  o.native_active=nativeActive;o.safe=safe;o.global_claimed=requestClaimed();
  const auto decision=history.gate.observe(o);
  if(decision.eligible) {
    boundedstage::Writer<4096> out;
    out.literal("[steersmt-sparse-nia] {\"schema_version\":\"sparse_nia_eligible_v20\",\"method_state\":\"UNMEASURED\",\"pid\":").unsignedInteger(pid)
      .literal(",\"frontend\":").quoted(frontend).literal(",\"context\":").unsignedInteger(o.identity.context)
      .literal(",\"epoch\":").unsignedInteger(epoch).literal(",\"identity_generation\":").unsignedInteger(generation)
      .literal(",\"strategy_id\":").integer(budget.strategy_id).literal(",\"stage_kind\":").quoted(budget.stage_kind.c_str())
      .literal(",\"monotonic_ns\":").unsignedInteger(sample.monotonic_ns).literal(",\"sample_sequence\":").unsignedInteger(o.sequence)
      .literal(",\"query_elapsed_s\":").real(queryElapsed).literal(",\"effective_remaining_s\":").real(budget.effective_remaining_s)
      .literal(",\"global_remaining_s\":").real(budget.global_remaining_s).literal(",\"stage_remaining_s\":");
    if(budget.stage_remaining_s)out.real(*budget.stage_remaining_s);else out.literal("null");
    out.literal(",\"native_logic\":").quoted(nativeLogic).literal(",\"input_logic\":").quoted(sparseInputLogic.c_str())
      .literal(",\"eligible\":true,\"applied_as_supplement\":").bytes(priorEligible?"false":"true",priorEligible?5:4)
      .literal(",\"legacy_precedence\":true,\"global_unclaimed\":true,\"safe\":true,\"intervals\":[");
    for(size_t i=0;i<decision.intervals.size();++i) {
      const auto& w=decision.intervals[i];if(i)out.literal(",");
      out.literal("{\"from_monotonic_ns\":").unsignedInteger(w.from.wall_ns).literal(",\"to_monotonic_ns\":").unsignedInteger(w.to.wall_ns)
        .literal(",\"from_sequence\":").unsignedInteger(w.from.sequence).literal(",\"to_sequence\":").unsignedInteger(w.to.sequence)
        .literal(",\"from_safe\":").bytes(w.from.safe?"true":"false",w.from.safe?4:5)
        .literal(",\"to_safe\":").bytes(w.to.safe?"true":"false",w.to.safe?4:5)
        .literal(",\"actual_cpu_delta_ns\":").unsignedInteger(w.cpu_ns).literal(",\"actual_wall_delta_ns\":").unsignedInteger(w.wall_ns)
        .literal(",\"actual_conflict_delta\":").unsignedInteger(w.conflict_delta).literal(",\"actual_decision_delta\":").unsignedInteger(w.decision_delta)
        .literal(",\"cpu_wall_fraction\":").real(w.cpu_wall_fraction).literal("}");
    }
    out.literal("]}");(void)out.writeLine(telemetryFd());
  }
  return decision.eligible&&!priorEligible;
}
namespace {
// Construct only at a genuine admitted supported sample; disabled and startup
// invalidation paths do not construct/zero this622kB fixed buffer or alter heap.
alignas(::steersmt::lracoarse::Gate) unsigned char lraCoarseStorage[sizeof(::steersmt::lracoarse::Gate)];
::steersmt::lracoarse::Gate* lraCoarseHistory=nullptr;
uint64_t lraCoarseSequence=0,lraCoarseOwner=0;
void invalidateLraCoarseHistory() {
  if(lraCoarseHistory)lraCoarseHistory->invalidate(); // claim latch survives.
}
::steersmt::lracoarse::Gate& admittedLraCoarseHistory() {
  if(!lraCoarseHistory)
    lraCoarseHistory=new(lraCoarseStorage)::steersmt::lracoarse::Gate(
        ::steersmt::lracoarsehost::selectedProfile(::steersmt::lracoarsehost::settings()));
  return *lraCoarseHistory;
}
}
bool lraCoarseEnabled() {
  if(!state)return false;
  const auto& config=::steersmt::lracoarsehost::settings();
  return config.valid&&config.enabled&&sparseInputLogic=="QF_LRA";
}
bool observeLraCoarseNative(const ::steersmt::SearchSample& sample,
    const char* frontend,const char* nativeLogic,const void* context,
    uint64_t epoch,uint64_t generation,bool admitted,bool nativeActive,bool safe,
    uint64_t usableAtoms,const StageBudgetSnapshot& budget,double queryElapsed,
    bool priorEligible) {
  if(!lraCoarseEnabled()||!admitted)return false;
  if(!::steersmt::lracoarsehost::supportsNative(frontend,nativeLogic)) {
    invalidateLraCoarseHistory();return false;
  }
  boundedstage::ScopedEnvironment savedEnvironment;
  const uint64_t pid=getpid();
  if(lraCoarseOwner!=pid){lraCoarseOwner=pid;lraCoarseSequence=0;invalidateLraCoarseHistory();}
  const bool identityBound=activeFrontend.matches(pid,frontend,context,epoch)
      &&activeFrontend.generation==generation;
  const auto o=::steersmt::lracoarsehost::fromNative(sample,pid,frontend,nativeLogic,
      reinterpret_cast<uintptr_t>(context),epoch,generation,sparseInputLogic=="QF_LRA",
      identityBound,admitted,nativeActive,safe,usableAtoms,budget,queryElapsed,
      requestClaimed(),priorEligible,++lraCoarseSequence);
  const auto decision=admittedLraCoarseHistory().observe(o);
  if(decision.eligible) {
    boundedstage::Writer<8192> out;
    out.literal("[steersmt-lra-coarse] {\"schema_version\":\"lra_coarse_actual_endpoint_eligible_v23\",\"pid\":").unsignedInteger(pid)
      .literal(",\"frontend\":").quoted(frontend).literal(",\"context\":").unsignedInteger(o.identity.context)
      .literal(",\"epoch\":").unsignedInteger(epoch).literal(",\"identity_generation\":").unsignedInteger(generation)
      .literal(",\"strategy_id\":").integer(budget.strategy_id).literal(",\"stage_kind\":").quoted(budget.stage_kind.c_str())
      .literal(",\"native_logic\":").quoted(nativeLogic).literal(",\"input_logic\":\"QF_LRA\",\"monotonic_ns\":").unsignedInteger(sample.monotonic_ns)
      .literal(",\"sample_sequence\":").unsignedInteger(o.source_line).literal(",\"query_elapsed_s\":").real(queryElapsed)
      .literal(",\"global_remaining_s\":").real(budget.global_remaining_s).literal(",\"effective_remaining_s\":").real(budget.effective_remaining_s)
      .literal(",\"stage_remaining_s\":");
    if(budget.stage_remaining_s)out.real(*budget.stage_remaining_s);else out.literal("null");
    out.literal(",\"eligible\":true,\"legacy_precedence\":true,\"global_unclaimed\":true,\"safe\":true,\"interpolation\":false,\"intervals\":[");
    for(size_t i=0;i<decision.windows.size();++i) {
      const auto& w=decision.windows[i];if(i)out.literal(",");
      out.literal("{\"from_monotonic_ns\":").unsignedInteger(w.from.wall_ns).literal(",\"to_monotonic_ns\":").unsignedInteger(w.to.wall_ns)
        .literal(",\"from_cpu_ns\":").unsignedInteger(w.from.cpu_ns).literal(",\"to_cpu_ns\":").unsignedInteger(w.to.cpu_ns)
        .literal(",\"from_sequence\":").unsignedInteger(w.from.source_line).literal(",\"to_sequence\":").unsignedInteger(w.to.source_line)
        .literal(",\"from_safe\":").bytes(w.from.safe?"true":"false",w.from.safe?4:5)
        .literal(",\"to_safe\":").bytes(w.to.safe?"true":"false",w.to.safe?4:5)
        .literal(",\"actual_cpu_delta_s\":").real(w.cpu_s).literal(",\"actual_wall_delta_s\":").real(w.wall_s)
        .literal(",\"actual_conflict_delta\":").unsignedInteger(w.conflicts).literal(",\"actual_decision_delta\":").unsignedInteger(w.decisions)
        .literal(",\"conflicts_per_cpu_s\":").real(w.conflict_rate).literal(",\"decisions_per_cpu_s\":").real(w.decision_rate)
        .literal(",\"observed_nonempty_trail_samples\":").unsignedInteger(w.trail_samples).literal(",\"repeated_observed_trail_fraction\":");
      if(w.repeat_known)out.real(w.repeat_fraction);else out.literal("null");
      out.literal(",\"max_recorded_admitted_wall_gap_s\":").real(w.max_logged_gap_s).literal("}");
    }
    out.literal("],\"conflict_ratios\":[");
    for(size_t i=0;i<2;++i){if(i)out.literal(",");out.real(decision.conflict_ratios[i]);}
    out.literal("],\"decision_ratios\":[");
    for(size_t i=0;i<2;++i){if(i)out.literal(",");if(decision.decision_ratio_known[i])out.real(decision.decision_ratios[i]);else out.literal("null");}
    out.literal("],\"secondary_supported\":[");
    for(size_t i=0;i<2;++i){if(i)out.literal(",");out.bytes(decision.secondary[i]?"true":"false",decision.secondary[i]?4:5);}
    out.literal("]}");(void)out.writeLine(telemetryFd());
  }
  return decision.eligible&&!priorEligible;
}
void reportFocusSnapshotProvenance(bool nativeVsidsApplied,bool activityAvailable,
    std::optional<size_t> eligibleVariablePool,size_t renderedCandidatesSeen,size_t assigned,
    size_t unassigned,size_t invalidScores,size_t selectedScores) {
  if(!focusSnapshotEnabled())return;
  const auto budget=stageBudgetSnapshot();boundedstage::Writer<2048> out;
  const char* mode=eligibleVariablePool?(nativeVsidsApplied?"native_vsids_ranked":"native_activity_unavailable")
      :"unsupported_backend_unchanged";
  out.literal("[steersmt-focus] {\"schema_version\":\"focus_snapshot_request_v20\",\"method_state\":\"UNMEASURED\",\"pid\":").unsignedInteger(getpid())
    .literal(",\"frontend\":").quoted(activeFrontend.name.c_str()).literal(",\"mode\":").quoted(mode)
    .literal(",\"native_vsids_applied\":").bytes(nativeVsidsApplied?"true":"false",nativeVsidsApplied?4:5)
    .literal(",\"activity_available\":").bytes(activityAvailable?"true":"false",activityAvailable?4:5)
    .literal(",\"eligible_variable_pool\":");if(eligibleVariablePool)out.unsignedInteger(*eligibleVariablePool);else out.literal("null");
  out.literal(",\"rendered_candidates_seen\":");if(eligibleVariablePool)out.unsignedInteger(renderedCandidatesSeen);else out.literal("null");
  out.literal(",\"selected_assigned\":").unsignedInteger(assigned).literal(",\"selected_unassigned\":").unsignedInteger(unassigned)
    .literal(",\"invalid_activity_scores\":");if(eligibleVariablePool)out.unsignedInteger(invalidScores);else out.literal("null");
  out.literal(",\"selected_finite_activity_scores\":");if(eligibleVariablePool)out.unsignedInteger(selectedScores);else out.literal("null");
  out.literal(",\"strategy_id\":").integer(budget.strategy_id).literal(",\"epoch\":").unsignedInteger(activeFrontend.epoch)
    .literal(",\"identity_generation\":").unsignedInteger(activeFrontend.generation).literal("}");
  (void)out.writeLine(telemetryFd());
}
uint64_t frontendGeneration(){return activeFrontend.generation;}
bool timeoutRiskConfigured(){return ::steersmt::nativerisk::configured();}
void publishTimeoutRiskSample(const ::steersmt::timeoutprobe::Sample& sample){
  if(timeoutRiskConfigured())::steersmt::nativerisk::runtime().publish(sample);
}
void publishEagerBvTimeoutRiskSample(const ::steersmt::timeoutprobe::Sample& sample,
                                     const void* frontend_context, const void* native_context) {
  if (!timeoutRiskConfigured()) return;
  auto& runtime = ::steersmt::nativerisk::runtime();
  if (!runtime.wantsPhasePublisherContext()) {
    runtime.publish(sample);
    return;
  }
  namespace publisher = ::steersmt::riskphase;
  const auto stage = stageBudgetSnapshot();
  const auto& id = sample.identity;
  const publisher::PublisherIdentity raw{id.pid, id.context, id.epoch, id.generation,
      sample.query_start_ns, publisher::publisherFront(sample.frontend), publisher::publisherStage(sample.stage_kind)};
  const publisher::PublisherIdentity entered{activeFrontend.pid,
      reinterpret_cast<uintptr_t>(activeFrontend.context), activeFrontend.epoch, activeFrontend.generation,
      queryStartNs(), publisher::publisherFront(activeFrontend.name.c_str()),
      publisher::publisherStage(stage.stage_kind.c_str())};
  // Zero suppresses only this publisher projection. The original sample is
  // still published to native13 and the history variant without mutation.
  const auto alias = publisher::eagerPublisherContext(raw, entered, getpid(),
      reinterpret_cast<uintptr_t>(frontend_context), reinterpret_cast<uintptr_t>(native_context));
  runtime.publish(sample, alias);
}
bool timeoutRiskDue(uint64_t monotonicNow){
  return timeoutRiskConfigured()&&::steersmt::nativerisk::runtime().due(monotonicNow);
}
namespace {
struct RiskLocalAdmission {uint64_t pid=0,ready_ns=0,pool_ns=0,epoch=0,generation=0;const void* context=nullptr;const char* frontend=nullptr;};
RiskLocalAdmission riskLocal;
bool riskCurrent(const char* frontend,const void* context,uint64_t epoch,uint64_t generation){
  return state&&activeFrontend.pid==uint64_t(getpid())&&activeFrontend.name==frontend
      &&activeFrontend.context==context&&activeFrontend.epoch==epoch
      &&activeFrontend.generation==generation;
}
bool timeoutRiskFinalAdmission(uint64_t t){
  if(!timeoutRiskDue(t)||riskLocal.pid!=uint64_t(getpid())||!riskLocal.ready_ns
      ||t<riskLocal.ready_ns||t-riskLocal.ready_ns>250000000ULL
      ||!riskCurrent(riskLocal.frontend,riskLocal.context,riskLocal.epoch,riskLocal.generation))return false;
  const auto b=stageBudgetSnapshot();return ::steersmt::nativerisk::admissionBudgetAllows(b.global_remaining_s,b.effective_remaining_s)
      &&queryCallFloorAllows(t)&&productionRequestScopeAllowed();
}
}
bool timeoutRiskPoolAttempt(uint64_t t,bool safe,const char* frontend,const void* context,uint64_t epoch,uint64_t generation){
  if(!timeoutRiskConfigured())return true;
  if(!safe||!timeoutRiskDue(t)||!riskCurrent(frontend,context,epoch,generation))return false;
  const auto b=stageBudgetSnapshot();
  if(!::steersmt::nativerisk::admissionBudgetAllows(b.global_remaining_s,b.effective_remaining_s)
      ||!queryCallFloorAllows(t)||!productionRequestScopeAllowed())return false;
  if(riskLocal.pid!=uint64_t(getpid()))riskLocal=RiskLocalAdmission{};
  if(riskLocal.pool_ns&&(t<riskLocal.pool_ns||t-riskLocal.pool_ns<250000000ULL))return false;
  riskLocal.pid=getpid();riskLocal.pool_ns=t;return true;
}
bool recordTimeoutRiskReady(uint64_t t,bool safe,size_t atoms,const char* frontend,const void* context,uint64_t epoch,uint64_t generation){
  if(!timeoutRiskConfigured())return true;
  if(!safe||!atoms||!timeoutRiskDue(t)||!riskCurrent(frontend,context,epoch,generation))return false;
  riskLocal.pid=getpid();riskLocal.ready_ns=t;riskLocal.frontend=frontend;riskLocal.context=context;riskLocal.epoch=epoch;riskLocal.generation=generation;
  return timeoutRiskFinalAdmission(t);
}
bool timeOnlyControlPoolAttempt(uint64_t monotonicNow,bool safe,const char* frontend,
    const void* context,uint64_t epoch,uint64_t generation){
  if(!timeOnlyControlEnabled())return true;
  boundedstage::ScopedEnvironment environment;
  if(!safe||!context||!epoch||!generation||!frontend||requestClaimed()
     ||!activeFrontend.matches(getpid(),frontend,context,epoch)
     ||activeFrontend.generation!=generation||!timeOnlyControlClockReached(monotonicNow)
     ||(!asyncEnabled()&&timeOnlyControlShadowRecorded())||!productionRequestScopeAllowed())return false;
  // Attempts count neither SearchSamples nor CAS/API calls. Empty pools may
  // retry, but never perform an unbounded render scan on every native poll.
  static ::steersmt::timecontrol::PoolThrottle throttle;
  if(!throttle.allows(getpid(),reinterpret_cast<uintptr_t>(context),epoch,generation,monotonicNow))return false;
  return timeOnlyControlDue(monotonicNow);
}
bool recordTimeOnlyControlReady(uint64_t monotonicNow,bool safe,size_t allowedAtoms,
    const char* frontend,const void* context,uint64_t epoch,uint64_t generation,
    const char* nativeLogic,const char* legacyReason,bool legacyEligible){
  if(!timeOnlyControlEnabled())return false;
  boundedstage::ScopedEnvironment environment;
  if(!productionRequestScopeAllowed())return false;
  if(!safe||!allowedAtoms||!context||!epoch||!generation||!frontend||!nativeLogic
     ||!activeFrontend.matches(getpid(),frontend,context,epoch)
     ||activeFrontend.generation!=generation||requestClaimed()||!timeOnlyControlDue(monotonicNow))return false;
  ensureTimeOnlyOwner();
  if(!asyncEnabled()&&timeOnlyShadowRecorded)return false;
  const auto budget=stageBudgetSnapshot();
  if(!timeOnlyReadyReported){
    boundedstage::Writer<2048> out;
    out.literal("[steersmt-time-only] {\"schema_version\":\"time_only_control_ready_v29\",\"gate_channel\":\"time_only_control\",\"pid\":").unsignedInteger(getpid())
      .literal(",\"frontend\":").quoted(frontend).literal(",\"native_logic\":").quoted(nativeLogic)
      .literal(",\"context\":").unsignedInteger(reinterpret_cast<uintptr_t>(context))
      .literal(",\"epoch\":").unsignedInteger(epoch).literal(",\"identity_generation\":").unsignedInteger(generation)
      .literal(",\"monotonic_ns\":").unsignedInteger(monotonicNow).literal(",\"query_start_ns\":").unsignedInteger(state->start)
      .literal(",\"query_elapsed_ns\":").unsignedInteger(monotonicNow-state->start)
      .literal(",\"safe_point\":true,\"allowed_existing_atoms\":").unsignedInteger(allowedAtoms)
      .literal(",\"global_remaining_s\":").real(budget.global_remaining_s)
      .literal(",\"effective_remaining_s\":").real(budget.effective_remaining_s)
      .literal(",\"legacy_sample_reason\":").quoted(legacyReason?legacyReason:"unknown")
      .literal(",\"legacy_sample_eligible\":").bytes(legacyEligible?"true":"false",legacyEligible?4:5)
      .literal(",\"legacy_eligibility_used\":false,\"CAS_claimed_by_this_event\":false,\"timeout_predictor\":false,\"mode\":").quoted(asyncEnabled()?"async":"shadow").literal("}");
    (void)out.writeLine(telemetryFd());timeOnlyReadyReported=true;
  }
  if(!asyncEnabled())timeOnlyShadowRecorded=true;
  return true;
}
uint64_t enterFrontend(const char* frontend,const void* context,uint64_t epoch,uint64_t timestamp) {
  if(!state)return 0;
  const pid_t pid=getpid();
  if(!activeFrontend.matches(pid,frontend,context,epoch)) {
    clearFrontendHistory(activeFrontend.pid!=pid?"process_identity_changed":"frontend_context_or_epoch_changed",timestamp);
    activeFrontend.entered(frontend,context,epoch);
    nlohmann::json line={{"schema_version","cvc5_frontend_identity_v1"},{"pid",pid},
      {"sequence",activeFrontend.sequence},{"generation",activeFrontend.generation},
      {"monotonic_ns",timestamp},{"event","enter"},{"frontend",frontend},
      {"context",reinterpret_cast<uintptr_t>(context)},{"epoch",epoch}};
    const auto stage=stageBudgetSnapshot();
    line["strategy_id"]=stage.strategy_id;line["stage_budget_kind"]=stage.stage_kind;
    emitEvent("[steersmt-history] "+line.dump());
    if(timeoutRiskConfigured()) {
      ::steersmt::nativerisk::runtime().phaseFrontendEntry(
          timestamp,frontend,context,epoch,activeFrontend.generation,activeFrontend.sequence,stage.stage_kind.c_str());
    }
  }
  return activeFrontend.generation;
}
::steersmt::SparseLiaDecision observeSparseNative(const ::steersmt::SparseLiaObservation& sample) {
  const auto result=sparseLiaGate.observe(sample,
      ::steersmt::liainterval::settings().max_interval_conflict_delta);
  if(sample.original_lia)++sparseEventSequence;
  return result;
}
uint64_t sparseSequence(){return sparseEventSequence;}
void invalidateSparseLiaHistory(const char* reason) {
  if(!state)return;
  const auto timestamp=nowNs();
  clearFrontendHistory(reason,timestamp);
  if(sparseInputLogic!="QF_LIA")return;
  ensureSparseProcess(timestamp);
  emitSparseTransition(reason,timestamp,sparseCurrentIdentity,"discarded_previous");
  sparseLiaGate.invalidate(getpid());sparseCurrentIdentity.reset();
}
namespace {
// CONDITIONAL_UNMEASURED_PENDING_V18. These private helpers change only stage
// serialization; ordinary callback/history telemetry remains the V16 path.
void emitStageSparseTransition(const char* reason,uint64_t timestamp,
                               const char* identityRole) {
  (void)boundedstage::emitSparseTransition(telemetryFd(),getpid(),timestamp,
      ++sparseEventSequence,reason,identityRole);
}
void invalidateStageHistory(const char* reason) {
  if(sparseNiaEnabled())resetSparseNiaHistory();
  if(lraCoarseEnabled())invalidateLraCoarseHistory();
  const auto timestamp=nowNs();
  const pid_t pid=getpid();
  // Identical immediate invalidation/generation/sequence mutations to
  // clearFrontendHistory; stage records never hold an inherited identity.
  if(timeoutRiskConfigured())::steersmt::nativerisk::runtime().invalidate(timestamp);
  activeFrontend.invalidate(pid);
  sparseLiaGate.clear();sparseCurrentIdentity.reset();
  (void)boundedstage::emitHistory(telemetryFd(),pid,activeFrontend.sequence,
      activeFrontend.generation,timestamp,reason);
  if(timeoutRiskConfigured()) {
    ::steersmt::nativerisk::runtime().phaseStageEntry(timestamp,activeFrontend.sequence,reason);
  }
  if(sparseInputLogic!="QF_LIA")return;
  // clearFrontendHistory above has already discarded sparseCurrentIdentity,
  // so ensureSparseProcess would observe an empty inherited optional here.
  if(sparseLiaOwner!=pid) {
    sparseLiaGate.clear();sparseCurrentIdentity.reset();sparseLiaOwner=pid;
    sparseEventSequence=0;
    emitStageSparseTransition("process_identity_changed",timestamp,"discarded_inherited");
  }
  emitStageSparseTransition(reason,timestamp,"discarded_previous");
  sparseLiaGate.invalidate(pid);sparseCurrentIdentity.reset();
}
}
void noteUnboundedStage(int64_t strategyIndex){
  if(!state)return;
  boundedstage::ScopedEnvironment savedEnvironment;
  invalidateStageHistory("unbounded_native_stage_entry");
  nativeStageBudget.unbounded(strategyIndex);
  const auto b=stageBudgetSnapshot();
  (void)boundedstage::emitStage(telemetryFd(),b.strategy_id,b.stage_kind.c_str(),
      false,0,0,b.global_remaining_s,b.effective_remaining_s);
}
void notePortfolioStage(uint64_t strategyIndex,double timeoutMs,uint64_t beforeForkNs){
  if(!state)return;
  boundedstage::ScopedEnvironment savedEnvironment;
  invalidateStageHistory("finite_native_stage_entry");
  // This timestamp is captured in the original parent before either worker
  // or watchdog can run. Child scheduling cannot extend the observed budget.
  nativeStageBudget.begin(strategyIndex,
      beforeForkNs&&beforeForkNs<=nowNs()?timeoutMs:-1,beforeForkNs);
  const auto b=stageBudgetSnapshot();
  (void)boundedstage::emitStage(telemetryFd(),b.strategy_id,b.stage_kind.c_str(),
      true,timeoutMs,beforeForkNs,b.global_remaining_s,b.effective_remaining_s);
}
int telemetryFd(){return state&&state->originalStderr>=0?state->originalStderr:STDERR_FILENO;}
const ::steersmt::StallConfig& stallConfig(){return gateSettings.config;}
void emitEvent(const std::string& text){
  const std::string line=text+'\n';size_t off=0;
  while(off<line.size()){
    const ssize_t n=write(telemetryFd(),line.data()+off,line.size()-off);
    if(n<0&&errno==EINTR)continue;if(n<=0)break;off+=size_t(n);
  }
}
void reportRequestMetrics(double latency,const z3llm::LLMResponse& response,
                          const std::string& winner,unsigned calls,size_t rejected){
  metrics(latency,response,winner,calls,rejected);
}
void markGuidedChild(){splitChild=true;}
void emitAcceptedCandidates(const std::vector<std::vector<int>>& candidates,
                            const std::map<std::string,int>& allowed,
                            const std::string& pipeline){
  for(size_t i=0;i<candidates.size();++i){
    std::vector<std::string> expressions;
    for(int literal:candidates[i])for(const auto& atom:allowed){
      if(atom.second==literal){expressions.push_back(atom.first);break;}
      if(atom.second==-literal){expressions.push_back("(not "+atom.first+")");break;}
    }
    std::string clause;
    if(expressions.size()==candidates[i].size()){
      if(expressions.size()==1)clause=expressions.front();
      else {clause="(or";for(const auto& expression:expressions)clause+=" "+expression;clause+=")";}
    }
    const auto stage=stageBudgetSnapshot();
    nlohmann::json event={{"schema_version","cvc5_accepted_candidate_v1"},{"pid",getpid()},
      {"pipeline",pipeline},{"strategy_id",stage.strategy_id},{"candidate_id",i},
      {"literal_count",candidates[i].size()},{"native_literals",candidates[i]},
      {"constraint_smtlib",clause},{"mapping_complete",expressions.size()==candidates[i].size()},
      {"positive","or_of_literals"},{"negative","conjunction_of_complement_units"}};
    emitEvent("[steersmt-candidate] "+event.dump());
  }
}
bool startClaimedRequest(::steersmt::AsyncForkRequest& transport,
                         const z3llm::SolverSnapshot& snapshot,
                         const std::string& formula,const std::string& defaultAtom){
  if(!asyncEnabled()||!requestClaimed())return false;
  if(focusSnapshotEnabled()&&activeFrontend.name!="minisat_cdclt")
    reportFocusSnapshotProvenance(false,false,std::nullopt,0,
        snapshot.currentAssignment.size(),snapshot.unassignedAtoms.size(),0,0);
  const bool stub=offlineStub();const unsigned calls=stub?0:1;
  if(!stub&&(!*env("CVC5_LLM_API_KEY")
     ||std::strcmp(env("CVC5_LLM_MODEL"),"deepseek-flash")
     ||std::strcmp(env("CVC5_LLM_ENDPOINT"),"https://api.deepseek.com/chat/completions"))){
    emitEvent("[steersmt] CONFIG_REJECTED request_configuration api_calls=0");return false;
  }
  if(snapshot.nativeContext.requested) {
    const auto& context=snapshot.nativeContext;
    nlohmann::json event={{"schema_version","native_context_snapshot_v25"},
      {"pid",getpid()},{"backend",::steersmt::native_context::name(context.backend)},
      {"post_gate_only",true},{"allowed_atoms_unchanged",true},
      {"allowed_atoms",context.allowedAtomCount},{"atom_metadata_available",context.atomMetadataAvailable},
      {"clause_context_available",context.clauseContextAvailable},
      {"atom_metadata_records",nullptr},{"complete_context_clauses",nullptr},
      {"clause_refs_scanned",nullptr},{"literal_reads",nullptr},{"clause_text_bytes",nullptr},
      {"incomplete_clauses_skipped",nullptr},{"oversize_clauses_skipped",nullptr},
      {"precise_nla_origin_available",false},{"lbd_available",false},{"recency_available",false}};
    if(context.atomMetadataAvailable)event["atom_metadata_records"]=context.atoms.size();
    if(context.clauseContextAvailable)event["complete_context_clauses"]=context.clauses.size();
    if(context.clauseRefsScanned)event["clause_refs_scanned"]=*context.clauseRefsScanned;
    if(context.literalReads)event["literal_reads"]=*context.literalReads;
    if(context.clauseTextBytes)event["clause_text_bytes"]=*context.clauseTextBytes;
    if(context.incompleteClausesSkipped)event["incomplete_clauses_skipped"]=*context.incompleteClausesSkipped;
    if(context.oversizeClausesSkipped)event["oversize_clauses_skipped"]=*context.oversizeClausesSkipped;
    // Actual collector fields for the offline native functionality checks.
    // Real model requests retain the production provenance fields above.
    if(stub) {
      namespace nc=::steersmt::native_context;
      nlohmann::json diagnostic={{"offline_only",true},{"API_calls",0},
        {"atoms",nullptr},{"clauses",nullptr}};
      if(context.atomMetadataAvailable) {
        diagnostic["atoms"]=nlohmann::json::array();
        for(const auto& atom:context.atoms) {
          if(diagnostic["atoms"].size()>=nc::maxAtoms)break;
          const bool unassigned=atom.list==nc::AtomList::Unassigned;
          if(atom.index>=(unassigned?snapshot.unassignedAtoms.size():snapshot.currentAssignment.size()))continue;
          const std::string& text=unassigned?snapshot.unassignedAtoms[atom.index]
              :snapshot.currentAssignment[atom.index].first;
          if(text.size()>2000)continue;
          nlohmann::json row={{"list",unassigned?"UNASSIGNED":"CURRENT_PARTIAL_ASSIGNMENT"},
            {"index_0_based",atom.index},{"native_variable",atom.nativeVariable},
            {"atom",text},{"snapshot_value",nullptr},{"value",nullptr},
            {"decision_level",nullptr},{"user_scope",nullptr},{"introduction_user_scope",nullptr},
            {"reason",nullptr},{"activity",nullptr}};
          if(!unassigned)row["snapshot_value"]=snapshot.currentAssignment[atom.index].second;
          if(atom.value)row["value"]=*atom.value;
          if(atom.decisionLevel)row["decision_level"]=*atom.decisionLevel;
          if(atom.userScope)row["user_scope"]=*atom.userScope;
          if(atom.introScope)row["introduction_user_scope"]=*atom.introScope;
          if(atom.reasonKind!=nc::ReasonKind::Unknown&&atom.reasonKind!=nc::ReasonKind::Unassigned)
            row["reason"]=nc::name(atom.reasonKind);
          if(atom.activity&&std::isfinite(*atom.activity))row["activity"]=*atom.activity;
          diagnostic["atoms"].push_back(std::move(row));
        }
      }
      if(context.clauseContextAvailable) {
        diagnostic["clauses"]=nlohmann::json::array();size_t textBytes=0;
        for(const auto& clause:context.clauses) {
          if(diagnostic["clauses"].size()>=nc::maxClauses)break;
          if(clause.smtlib.size()>nc::maxClauseTextBytes-textBytes)continue;
          textBytes+=clause.smtlib.size();
          diagnostic["clauses"].push_back({{"smtlib",clause.smtlib},
            {"current_database_kind",nc::name(clause.databaseKind)},
            {"user_scope",clause.userScope},{"is_selected_atom_reason",clause.selectedAtomReason}});
        }
      }
      event["offline_diagnostic"]=std::move(diagnostic);
    }
    emitEvent("[steersmt-native-context] "+event.dump());
  }
  if(state->originalStderr>=0)dup2(state->originalStderr,STDERR_FILENO);
  std::cout.flush();std::cerr.flush();fflush(nullptr);
  return transport.start([snapshot,formula,stub,defaultAtom,calls]() {
      const auto begin=nowNs();z3llm::LLMResponse r;
      if(stub) {
        const unsigned delay=std::min(2000UL,std::strtoul(env("CVC5_STEER_STUB_DELAY_MS","0"),nullptr,10));
        std::this_thread::sleep_for(std::chrono::milliseconds(delay));
        r.valid=true;r.usageKnown=true;r.responseModel="offline-async-stub";
        if(*env("CVC5_STEER_STUB_CLAUSE_FILE")) {
          std::ifstream in(env("CVC5_STEER_STUB_CLAUSE_FILE"));std::string line;
          while(r.lemmas.size()<64&&std::getline(in,line))if(!line.empty())r.lemmas.push_back({line,{}});
        } else {
          std::string supplied=env("CVC5_STEER_STUB_CLAUSE");
          r.lemmas.push_back({supplied.empty()?defaultAtom:supplied,{}});
        }
      } else {
        z3llm::LLMClient client;
        client.setEnabled(true);client.setApiKey(env("CVC5_LLM_API_KEY"));
        client.setEndpoint(env("CVC5_LLM_ENDPOINT"));client.setModel(env("CVC5_LLM_MODEL"));
        client.setTimeout(30000);client.setFormula(formula);r=client.query(snapshot);
      }
      const double seconds=(nowNs()-begin)/1e9;
      // Completion metadata remains observable if the native solver finishes
      // before its next safe response-poll callback. Never print credentials.
      metrics(seconds,r,"helper_response_complete",calls);
      return ::steersmt::encodeResponse(r,seconds);
    },30000);
}

bool enabled(){return state!=nullptr;}
bool guidedChild(){return splitChild;}
__attribute__((visibility("default"))) void recordLemmaHandoffFinalResult(bool unsat) noexcept {
  ::steersmt::lemmahandoff::recordFinalResult(unsat);
}
void reportFinalMetrics() {
  // The upstream CLI normally _exit()s, so call explicitly before its exit.
  if(state && state->owner==getpid() && !state->attempted.load())
    emit("[steersmt-metrics] {\"api_attempt_count\":0,\"api_latency_s_total\":0,\"usage_known\":true,\"prompt_tokens\":0,\"completion_tokens\":0,\"fork_winner\":\"not_triggered\"}");
}
void noteBacktrack(unsigned long level) {
  if(splitChild&&!loggedBacktrack&&!std::strcmp(env("CVC5_STEER_OFFLINE_STUB"),"1")) {
    loggedBacktrack=true;
    emit("[steersmt] OFFLINE_GUIDED_BACKTRACK level="+std::to_string(level)+" permanent_clauses_retained=1");
  }
}
}

namespace cvc5::internal::prop::cadical {
namespace {
// OFFLINE_STUB-only actual observations. This is a partial exposed-state
// invariant, not a native trail/qhead/learned-database or full-state claim.
struct CadicalPartialSearch {
  bool native_available;
  bool native_in_search;
  bool native_in_conflict;
  uint64_t conflicts;
  uint64_t decisions;
  uint64_t restarts;
  uint64_t search_propagations;
  uint64_t native_trail_size;
  uint64_t native_decision_level;
  uint64_t observed_assignments_size;
  uint64_t observed_assignments_hash;
  uint64_t pending_external_clauses;
  uint64_t pending_propagations;
  bool processing_reason;
  bool found_solution;
};
bool sameCadicalPartialSearch(const CadicalPartialSearch& before,
                              const CadicalPartialSearch& after) {
  return before.native_available&&after.native_available
      &&before.native_in_search&&after.native_in_search
      &&!before.native_in_conflict&&!after.native_in_conflict
      &&before.native_available==after.native_available
      &&before.native_in_search==after.native_in_search
      &&before.native_in_conflict==after.native_in_conflict
      &&before.conflicts==after.conflicts
      &&before.decisions==after.decisions
      &&before.restarts==after.restarts
      &&before.search_propagations==after.search_propagations
      &&before.native_trail_size==after.native_trail_size
      &&before.native_decision_level==after.native_decision_level
      &&before.observed_assignments_size==after.observed_assignments_size
      &&before.observed_assignments_hash==after.observed_assignments_hash
      &&before.pending_external_clauses==after.pending_external_clauses
      &&before.pending_propagations==after.pending_propagations
      &&before.processing_reason==after.processing_reason
      &&before.found_solution==after.found_solution
      ;
}
void emitCadicalPartialSearch(const char* event,const char* where,
    const void* context,uint64_t epoch,uint64_t generation,
    const CadicalPartialSearch& before,const CadicalPartialSearch* after=nullptr) {
  steer::boundedstage::Writer<4096> out;
  out.literal("[steersmt] ").bytes(event,std::strlen(event)).literal(" where=").bytes(where,std::strlen(where));
  if(after)out.literal(" equal=").bytes(sameCadicalPartialSearch(before,*after)?"1":"0",1);
  out.literal(" state={\"schema_version\":\"cadical_partial_preservation_v21\",\"scope\":\"partial_exposed_native_and_observed_assignments\",\"pid\":")
      .unsignedInteger(getpid()).literal(",\"context\":").unsignedInteger(reinterpret_cast<uintptr_t>(context))
      .literal(",\"epoch\":").unsignedInteger(epoch).literal(",\"identity_generation\":").unsignedInteger(generation)
      .literal(",\"full_native_trail_hash\":null,\"native_qhead\":null,\"learned_database\":null,\"before\":");
  const auto state=[&](const CadicalPartialSearch& value) {
    out.literal("{");
    out.literal("\"native_available\":").bytes(value.native_available?"true":"false",value.native_available?4:5);
    out.literal(",\"native_in_search\":").bytes(value.native_in_search?"true":"false",value.native_in_search?4:5);
    out.literal(",\"native_in_conflict\":").bytes(value.native_in_conflict?"true":"false",value.native_in_conflict?4:5);
    out.literal(",\"conflicts\":").unsignedInteger(value.conflicts);
    out.literal(",\"decisions\":").unsignedInteger(value.decisions);
    out.literal(",\"restarts\":").unsignedInteger(value.restarts);
    out.literal(",\"search_propagations\":").unsignedInteger(value.search_propagations);
    out.literal(",\"native_trail_size\":").unsignedInteger(value.native_trail_size);
    out.literal(",\"native_decision_level\":").unsignedInteger(value.native_decision_level);
    out.literal(",\"observed_assignments_size\":").unsignedInteger(value.observed_assignments_size);
    out.literal(",\"observed_assignments_hash\":").unsignedInteger(value.observed_assignments_hash);
    out.literal(",\"pending_external_clauses\":").unsignedInteger(value.pending_external_clauses);
    out.literal(",\"pending_propagations\":").unsignedInteger(value.pending_propagations);
    out.literal(",\"processing_reason\":").bytes(value.processing_reason?"true":"false",value.processing_reason?4:5);
    out.literal(",\"found_solution\":").bytes(value.found_solution?"true":"false",value.found_solution?4:5);
    out.literal("}");
  };
  state(before);
  if(after){out.literal(",\"after\":");state(*after);}
  out.literal("}");(void)out.writeLine(steer::telemetryFd());
}
[[noreturn]] void rejectCadicalPartialSearch(const char* where) {
  constexpr char prefix[]="[steersmt] OFFLINE_PRESERVATION_REJECT where=";
  constexpr char suffix[]=" partial_invariant_failed=1\n";
  (void)steer::boundedstage::writeBytes(steer::telemetryFd(),prefix,sizeof(prefix)-1);
  (void)steer::boundedstage::writeBytes(steer::telemetryFd(),where,std::strlen(where));
  (void)steer::boundedstage::writeBytes(steer::telemetryFd(),suffix,sizeof(suffix)-1);
  constexpr char verdict[]="unknown\n";(void)steer::boundedstage::writeBytes(STDOUT_FILENO,verdict,sizeof(verdict)-1);
  _exit(1);
}
}
struct PendingSteerRequest {
  ::steersmt::AsyncForkRequest transport;
  std::map<std::string,int> atoms;
  uint64_t epoch=0,started=0,lastPoll=0,generation=0;
  pid_t attributionHelperPid=-1;
};
void CadicalPropagator::shadowSteer() { sampleSteerGate(true); }
::steersmt::StallDecision CadicalPropagator::sampleSteerGate(bool shadow) {
  using namespace steer;
  const uint64_t t=nowNs();
  // The identity epoch must remain stable even while expensive sampling is
  // deferred and d_stallGate has not yet been allocated.
  if(!d_stallEpoch)d_stallEpoch=t;
  const uint64_t generation=enterFrontend("cadical_cdclt",this,d_stallEpoch,t);
  if(generation!=d_stallIdentityGeneration) {
    d_stallIdentityGeneration=generation;d_stallLastSample=0;
    if(d_stallGate)d_stallGate.reset(new ::steersmt::StallGate(gateSettings.config));
  }
  if(timeoutRiskConfigured()||::steersmt::timeoutprobe::settings().enabled) {
    cvc5::internal::prop::steer::boundedstage::ScopedEnvironment observationEnvironment;
    namespace probe=::steersmt::timeoutprobe;
    static thread_local probe::Cadence cadence;
    const probe::Identity identity{uint64_t(getpid()),reinterpret_cast<uintptr_t>(this),d_stallEpoch,generation};
    if(cadence.due(identity,t)) {
      const auto native=d_solver.steer_search_snapshot();
      const auto budget=stageBudgetSnapshot();
      const auto logic=d_proxy->steerLogic();
      probe::Sample sample;sample.identity=identity;sample.sequence=cadence.sequence;
      sample.monotonic_ns=t;sample.query_start_ns=state->start;
      sample.frontend="cadical_cdclt";sample.native_logic=logic.c_str();
      sample.input_logic=sparseInputLogic.c_str();sample.native_point="cdclt_callback";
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
      sample.safe_point=native.available&&native.in_search&&!native.in_conflict
          &&d_new_clauses.empty()&&d_propagations.empty()&&!d_processing_reason&&!d_found_solution;
      if(timeoutRiskConfigured())publishTimeoutRiskSample(sample);
      if(::steersmt::timeoutprobe::settings().enabled)(void)probe::emit(telemetryFd(),sample);
    }
    ::steersmt::StallDecision out;out.reason=timeoutRiskConfigured()?"whole_query_timeout_risk":"probe_only";return out;
  }
  // Notify switches even when this propagator's rate sample is throttled.
  if(sparseOriginalLia)
    observeSparseIdentity(this,d_stallEpoch,d_proxy->steerLogic(),
                          stageBudgetSnapshot(),t);
  if(!::steersmt::shouldCollectExpensiveObservation(!shadow,
       bool(d_pendingSteer),false,state->attempted.load(std::memory_order_relaxed))) {
    ::steersmt::StallDecision out;out.reason="postclaim_stop";return out;
  }
  if(const auto* deferred=::steersmt::deferExpensiveObservation(
       bool(d_pendingSteer),(t-state->start)/1e9,effectiveRemainingSeconds(),gateSettings.config)) {
    ::steersmt::StallDecision out;out.reason=deferred;return out;
  }
  if(d_stallLastSample && t-d_stallLastSample<250000000ULL) {
    ::steersmt::StallDecision out;out.reason="sample_throttled";return out;
  }
  d_stallLastSample=t;
  if(!d_stallGate) {
    d_stallGate.reset(new ::steersmt::StallGate(gateSettings.config));
  }
  ::steersmt::SearchSample sample;
  sample.monotonic_ns=t;sample.epoch=d_stallEpoch;
  timespec cpu{};
  if(clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&cpu)==0)
    sample.process_cpu_ns=uint64_t(cpu.tv_sec)*1000000000ULL+cpu.tv_nsec;
  const auto native=d_solver.steer_search_snapshot();
  if(native.available) {
    sample.conflicts=native.conflicts;sample.decisions=native.decisions;
    sample.restarts=native.restarts;sample.propagations=native.search_propagations;
  }
  uint64_t hash=1469598103934665603ULL;
  for(const auto& lit:d_assignments) {
    hash^=uint64_t(lit.getSatVariable())*2+uint64_t(lit.isNegated());
    hash*=1099511628211ULL;
  }
  sample.observed_trail_hash=hash;
  sample.observed_trail_size=d_assignments.size();
  size_t atoms=0;
  for(const auto& info:d_var_info)
    if(info.is_active&&info.is_theory_atom&&!info.is_fixed)++atoms;
  const std::string observed=d_stallGate->observe(sample);
  const double elapsed=(t-state->start)/1e9;
  const auto budgets=stageBudgetSnapshot();
  const bool safe=native.available&&native.in_search&&!native.in_conflict
      &&d_new_clauses.empty()&&d_propagations.empty()&&!d_processing_reason
      &&!d_found_solution;
  auto gate=d_stallGate->evaluate(t,elapsed,budgets.effective_remaining_s,
                                safe,atoms>0,!shadow&&state->attempted.load());
  const bool legacyEligible=gate.eligible;
  const std::string legacyReason=gate.reason;
  ::steersmt::SparseLiaObservation sparseObservation;
  sparseObservation.sample=sample;sparseObservation.pid=getpid();
  sparseObservation.context=reinterpret_cast<uintptr_t>(this);
  sparseObservation.epoch_present=true;
  if(budgets.strategy_id>=0)sparseObservation.strategy_id=budgets.strategy_id;
  sparseObservation.stage_budget_kind=budgets.stage_kind;
  sparseObservation.original_lia=sparseInputLogic=="QF_LIA";
  sparseObservation.native_lia=d_proxy->steerLogic()=="QF_LIA";
  sparseObservation.admitted_native_sample=observed=="first_sample"||observed=="sample_recorded"
      ||observed=="epoch_reset"||observed=="counter_reset";
  sparseObservation.native_available=native.available;
  sparseObservation.safe_point=safe;sparseObservation.usable_atoms=atoms;
  sparseObservation.query_elapsed_s=elapsed;
  sparseObservation.global_remaining_s=budgets.global_remaining_s;
  sparseObservation.stage_remaining_s=budgets.stage_remaining_s;
  sparseObservation.effective_remaining_s=budgets.effective_remaining_s;
  const auto sparse=sparseLiaGate.observe(sparseObservation,
      ::steersmt::liainterval::settings().max_interval_conflict_delta);
  const uint64_t sparseSequence=sparseInputLogic=="QF_LIA"?++sparseEventSequence:0;
  const bool sparseEligible=sparse.eligible&&(shadow||!state->attempted.load());
  if(!gate.eligible&&sparseEligible) {
    gate.eligible=true;gate.reason="sparse_lia_aggregate_v2";
  }
  if(sparseNiaEnabled()&&observeSparseNiaNative(sample,"cadical_cdclt",
       d_proxy->steerLogic().c_str(),this,d_stallEpoch,generation,
       sparseObservation.admitted_native_sample,native.available&&native.in_search,
       safe,atoms,budgets,elapsed,gate.eligible)) {
    gate.eligible=true;gate.reason="sparse_nia_low_conflicts_high_decisions_v1";
  }
  int expected=0;
  const bool first=shadow&&gate.eligible&&state->shadowTriggered.compare_exchange_strong(expected,1);
  std::ostringstream log;
  log<<std::setprecision(17);
  auto optional=[](const auto& value) {
    if(!value)return std::string("null");
    std::ostringstream text;text<<std::setprecision(17)<<*value;return text.str();
  };
  log<<(shadow?"[steersmt-shadow] ":"[steersmt-search] ")<<"{\"schema_version\":\"cvc5_native_search_v3_sparse_lia\",\"mode\":"<<json(shadow?"shadow":"async")
      <<(shadow?",\"api_calls\":0":"")<<",\"pid\":"<<getpid()
      <<",\"monotonic_ns\":"<<t<<",\"epoch\":"<<d_stallEpoch
      <<",\"context\":"<<reinterpret_cast<uintptr_t>(this)
      <<",\"query_elapsed_s\":"<<elapsed<<",\"remaining_s\":"<<budgets.effective_remaining_s
      <<",\"query_start_ns\":"<<state->start
      <<",\"query_clock_source\":"<<json(state->launcherClock?"launcher_monotonic":"library_initialization_monotonic")
      <<",\"global_remaining_s\":"<<budgets.global_remaining_s
      <<",\"stage_remaining_s\":"<<optional(budgets.stage_remaining_s)
      <<",\"effective_remaining_s\":"<<budgets.effective_remaining_s
      <<",\"strategy_id\":"<<(budgets.strategy_id<0?"null":std::to_string(budgets.strategy_id))
      <<",\"stage_budget_kind\":"<<json(budgets.stage_kind)
      <<",\"logic\":"<<json(d_proxy->steerLogic())
      <<",\"native_available\":"<<(native.available?"true":"false")
      <<",\"conflicts\":"<<optional(sample.conflicts)
      <<",\"decisions\":"<<optional(sample.decisions)
      <<",\"restarts\":"<<optional(sample.restarts)
      <<",\"propagations\":"<<optional(sample.propagations)
      <<",\"process_cpu_ns\":"<<optional(sample.process_cpu_ns)
      <<",\"native_trail_size\":"<<(native.available?std::to_string(native.trail_size):"null")
      <<",\"observed_trail_size\":"<<d_assignments.size()
      <<",\"observed_trail_hash\":"<<hash
      <<",\"native_decision_level\":"<<(native.available?std::to_string(native.decision_level):"null")
      <<",\"usable_atoms\":"<<atoms<<",\"safe_point\":"<<(safe?"true":"false")
      <<",\"sample_event\":"<<json(observed)<<",\"gate_reason\":"<<json(gate.reason)
      <<",\"input_logic_metadata\":"<<json(sparseInputLogic)
      <<",\"sparse_event_sequence\":"<<(sparseSequence?std::to_string(sparseSequence):"null")
      <<",\"legacy_would_trigger\":"<<(legacyEligible?"true":"false")
      <<",\"legacy_gate_reason\":"<<json(legacyReason)
      <<",\"sparse_lia\":"<<sparseEvidence(sparse)
      <<",\"trigger_channel\":"<<json(gate.reason=="sparse_nia_low_conflicts_high_decisions_v1"?"sparse_nia_low_conflicts_high_decisions_v1":(gate.eligible?(legacyEligible?"legacy_rate_drop":"sparse_lia_aggregate_v2"):"none"))
      <<",\"would_trigger\":"<<(gate.eligible?"true":"false")
      <<",\"first_global_trigger\":"<<(first?"true":"false")
      <<",\"rate_clock\":\"process_cpu\",\"window_s\":"<<gateSettings.config.window_s<<",\"conflict_ratios\":["
      <<optional(gate.conflict_ratios[0])<<','<<optional(gate.conflict_ratios[1])
      <<"],\"window_conflicts\":[";
  for(size_t i=0;i<3;++i) {
    if(i)log<<',';
    log<<(gate.rates_available?std::to_string(gate.windows[i].conflicts):"null");
  }
  log<<"]}";
  // Direct inherited harness descriptor avoids native portfolio's buffered
  // stderr pipe filling during a long running stage.
  std::string line=log.str()+'\n';size_t off=0;
  const int fd=state->originalStderr>=0?state->originalStderr:STDERR_FILENO;
  while(off<line.size()) {
    ssize_t n=write(fd,line.data()+off,line.size()-off);
    if(n<0&&errno==EINTR)continue;
    if(n<=0)break;
    off+=size_t(n);
  }
  return gate;
}

void CadicalPropagator::maybeSteer() {
  using namespace steer;
  const bool control=timeOnlyControlEnabled();
  const bool controlShadow=control&&!std::strcmp(env("CVC5_STEER_MODE"),"shadow");
  if(!std::strcmp(env("CVC5_STEER_MODE"),"shadow")&&!controlShadow) {
    if(state)shadowSteer();
    return;
  }
  if((std::strcmp(env("CVC5_STEER_MODE"),"async")&&!controlShadow)||!state)return;
  const auto observedGate=sampleSteerGate(controlShadow);
  const bool stub=!std::strcmp(env("CVC5_STEER_OFFLINE_STUB"),"1");
  // Defining this closure allocates nothing. No fingerprint is computed on
  // the real API path: every call below is guarded by the existing stub flag.
  const auto partialSearch=[&]() {
    CadicalPartialSearch out{};
    const auto native=d_solver.steer_search_snapshot();
    out.native_available=native.available;out.native_in_search=native.in_search;
    out.native_in_conflict=native.in_conflict;out.conflicts=native.conflicts;
    out.decisions=native.decisions;out.restarts=native.restarts;
    out.search_propagations=native.search_propagations;out.native_trail_size=native.trail_size;
    out.native_decision_level=native.decision_level;
    out.observed_assignments_size=d_assignments.size();out.observed_assignments_hash=1469598103934665603ULL;
    for(const auto& literal:d_assignments) {
      out.observed_assignments_hash^=uint64_t(literal.getSatVariable())*2+uint64_t(literal.isNegated());
      out.observed_assignments_hash*=1099511628211ULL;
    }
    out.pending_external_clauses=d_new_clauses.size();out.pending_propagations=d_propagations.size();
    out.processing_reason=d_processing_reason;out.found_solution=d_found_solution;
    return out;
  };
  const auto current=d_solver.steer_search_snapshot();
  const bool safe=current.available&&current.in_search&&!current.in_conflict
      &&d_new_clauses.empty()&&d_propagations.empty()&&!d_processing_reason
      &&!d_found_solution;
  namespace lh = ::steersmt::lemmahandoff;
  namespace ac = ::steersmt::attribution;
  pid_t attributionHelperPid=-1;
  const auto trace = [&](ac::Event event, int candidate=-1, bool negative=false,
                          pid_t branchPid=-1, std::string_view verdict={}, int waitStatus=-1) noexcept {
    ac::Side side=ac::Side::Unknown;
    ac::Verdict outcome=ac::Verdict::Unknown;
    if(event==ac::Event::BRANCH_START||event==ac::Event::BRANCH_RESULT) {
      side=candidate==-1?ac::Side::Unguided:candidate<0?ac::Side::Unknown
          :negative?ac::Side::Negative:ac::Side::Positive;
      if(event==ac::Event::BRANCH_RESULT)
        outcome=verdict=="sat"?ac::Verdict::Sat:verdict=="unsat"?ac::Verdict::Unsat
            :verdict=="unknown"?ac::Verdict::Unknown:ac::Verdict::Error;
    }
    ac::emit(event,ac::Backend::CaDiCaL,state->start,getpid(),attributionHelperPid,
             candidate,side,branchPid,outcome,waitStatus,telemetryFd());
  };
  const auto currentAtomId = [this](int variable) -> std::optional<uint64_t> {
    const auto index = static_cast<size_t>(variable);
    if (index == 0 || index >= d_var_info.size() || !d_var_info[index].is_active
        || !d_var_info[index].is_theory_atom) return std::nullopt;
    const auto node = d_proxy->getNode(SatLiteral(index, false));
    if (node.isNull()) return std::nullopt;
    return node.getId();
  };
  if (lh::enabled()) {
    auto& currentHandoff = lh::nativeState();
    if (currentHandoff.context == this && currentHandoff.receiver) {
      if (current_user_level() != 0 || effectiveRemainingSeconds() <= 0) {
        currentHandoff.receiver.reset();
        currentHandoff.plan.reset();
      } else if (safe) {
        const auto now = nowNs();
        if (now >= currentHandoff.nextPollNs) {
          currentHandoff.nextPollNs = now + 2000000;
          lh::Proof proof;
          const auto read = currentHandoff.receiver->receive(proof);
          if (read == lh::Status::PeerClosed || read == lh::Status::SystemError
              || read == lh::Status::WrongRole) {
            currentHandoff.receiver.reset();
            currentHandoff.plan.reset();
          } else if (read == lh::Status::Ok && currentHandoff.plan
                     && proof.scope == currentHandoff.token
                     && lh::stillMapped(*currentHandoff.plan, proof.candidate, currentAtomId)) {
            try {
              lh::Clauses derived;
              if (!lh::mapRefutation(currentHandoff.plan->clauses[proof.candidate], proof.side,
                                     derived)) return;
              const auto observeRequest = ::steersmt::proofobserve::requested();
              const auto observeChoice = ::steersmt::proofobserve::chooseCurrent(observeRequest);
              if (observeRequest != ::steersmt::proofobserve::Request::Productive)
                (void)::steersmt::proofobserve::eligible(observeChoice, proof.scope, proof.candidate,
                    proof.side == lh::RefutedSide::Negative, derived.size(), false, false);
              for (auto& clause : derived) {
                SatClause queued;
                for (int literal : clause) queued.emplace_back(std::abs(literal), literal < 0);
                if (!observeChoice.suppress) {
                  add_clause(queued);
                  currentHandoff.mustHoldOnSat.push_back(std::move(clause));
                }
              }
              if (!observeChoice.suppress) {
              ac::emitCurrent(ac::Event::LEMMA_IMPORT, int(proof.candidate),
                    proof.side == lh::RefutedSide::Negative ? ac::Side::Negative : ac::Side::Positive,
                    proof.scope, int(derived.size()));
              emitEvent("[steersmt-lemma-handoff] IMPORT scope=" + std::to_string(proof.scope)
                        + " candidate=" + std::to_string(proof.candidate)
                        + " refuted_side=" + (proof.side == lh::RefutedSide::Negative ? "neg" : "pos")
                        + " required_clauses=" + std::to_string(derived.size())
                        + " native_queue_nonempty=" + std::to_string(!d_new_clauses.empty())
                        + " monotonic_ns=" + std::to_string(nowNs()));
              }
            } catch (...) {
              std::cout << "unknown" << std::endl;
              _exit(1);
            }
            return;
          }
        }
      }
    }
  }
  z3llm::LLMResponse response;
  double latency=0;
  const unsigned calls=stub?0:1;
  std::map<std::string,int> atoms;
  if(d_pendingSteer) {
    const auto t=nowNs();
    if(d_pendingSteer->lastPoll && t-d_pendingSteer->lastPoll<20000000ULL)return;
    d_pendingSteer->lastPoll=t;
    attributionHelperPid=d_pendingSteer->attributionHelperPid;
    const auto result=d_pendingSteer->transport.pollResult();
    if(result.status==::steersmt::AsyncForkRequest::Status::Pending) {
      return;
    }
    if(result.status!=::steersmt::AsyncForkRequest::Status::Ready) {
      response.apiError=true;
      trace(ac::Event::RESPONSE_FAILED);
      emit("[steersmt] ASYNC_RESULT status=failed reason="+result.reason);
      metrics((t-d_pendingSteer->started)/1e9,response,"request_failed_unguided_continues",calls);
      d_pendingSteer.reset();return;
    }
    // The response can be ready while the SAT solver is resolving a conflict.
    // Keep the completed payload until a genuine safe callback is reached.
    if(!safe)return;
    if(d_pendingSteer->generation!=frontendGeneration()
       ||d_pendingSteer->epoch!=d_stallEpoch
       ||!::steersmt::decodeResponse(result.payload,response,latency)) {
      trace(ac::Event::RESPONSE_FAILED);
      response.apiError=true;metrics(0,response,"invalid_ipc_or_epoch",calls);
      d_pendingSteer.reset();return;
    }
    trace(response.valid&&!response.apiError?ac::Event::RESPONSE_OBSERVED:ac::Event::RESPONSE_FAILED);
    for(const auto& entry:d_pendingSteer->atoms) {
      const auto var=size_t(entry.second);
      if(var>=d_var_info.size())continue;
      const auto& info=d_var_info[var];
      if(!info.is_active||!info.is_theory_atom||info.is_fixed)continue;
      const auto node=d_proxy->getNode(SatLiteral(var,false));
      if(node.isNull())continue;
      try {if(parse(node.toString()).str()==entry.first)atoms.insert(entry);}catch(...){}
    }
    emit("[steersmt] ASYNC_RESULT status=complete helper_reaped=1 current_conflicts="
        +std::to_string(current.conflicts)+" response_latency_s="+std::to_string(latency));
    d_pendingSteer.reset();
    if(effectiveRemainingSeconds()<60) {
      metrics(latency,response,"insufficient_branch_budget_unguided_continues",calls);return;
    }
  } else {
    if(state->attempted.load(std::memory_order_relaxed)){sampleSteerGate(false);return;}
    auto gate=observedGate;
    if(control){gate.eligible=timeOnlyControlClockReached(nowNs());gate.reason="time_only_control";}
    if(timeoutRiskConfigured()){gate.eligible=timeoutRiskDue(nowNs());gate.reason="whole_query_timeout_risk";}
    const bool forced=!timeoutRiskConfigured()&&!control&&stub&&!std::strcmp(env("CVC5_STEER_STUB_FORCE_GATE"),"1");
    if((!gate.eligible&&!forced)||!safe||(controlShadow&&timeOnlyControlShadowRecorded()))return;
    const uint64_t requestNow=nowNs();
    const double elapsed=(requestNow-state->start)/1e9;
    if(control&&!timeOnlyControlPoolAttempt(requestNow,safe,"cadical_cdclt",this,d_stallEpoch,d_stallIdentityGeneration))return;
    if(timeoutRiskConfigured()&&!timeoutRiskPoolAttempt(requestNow,safe,"cadical_cdclt",this,d_stallEpoch,d_stallIdentityGeneration))return;
    if(effectiveRemainingSeconds()<90)return;
    if(!queryCallFloorAllows(requestNow))return;
    if(!productionRequestScopeAllowed())return;
    if(!controlShadow&&!stub&&(!*env("CVC5_LLM_API_KEY")
       ||std::strcmp(env("CVC5_LLM_MODEL"),"deepseek-flash")
       ||std::strcmp(env("CVC5_LLM_ENDPOINT"),"https://api.deepseek.com/chat/completions"))) {
      int expected=0;
      if(state->attempted.compare_exchange_strong(expected,1)) {
        response.apiError=true;metrics(0,response,"configuration_error",0);
      }
      return;
    }
    z3llm::SolverSnapshot snapshot;
    snapshot.logic=d_proxy->steerLogic();snapshot.nativeCountersAvailable=true;
    snapshot.nativeClauseCountAvailable=false;
    snapshot.totalConflicts=current.conflicts;snapshot.totalRestarts=current.restarts;
    snapshot.totalDecisions=current.decisions;snapshot.elapsedSeconds=elapsed;
    snapshot.nativeDecisionDepth=current.decision_level;
    snapshot.effectiveRemainingSeconds=effectiveRemainingSeconds();
    snapshot.guidanceGateReason=forced?"offline_forced":gate.reason;
    for(size_t var=1;var<d_var_info.size();++var) {
      const auto& info=d_var_info[var];
      if(!info.is_active||!info.is_theory_atom||info.is_fixed)continue;
      const auto node=d_proxy->getNode(SatLiteral(var,false));
      if(node.isNull())continue;
      std::string atom;
      try {atom=parse(node.toString()).str();}catch(...){continue;}
      if(atom.size()>2000)continue;
      if((info.assignment&&snapshot.currentAssignment.size()>=30)
         ||(!info.assignment&&snapshot.unassignedAtoms.size()>=50))continue;
      if(!atoms.emplace(atom,int(var)).second)continue;
      if(info.assignment)snapshot.currentAssignment.emplace_back(atom,info.assignment>0);
      else snapshot.unassignedAtoms.push_back(atom);
    }
    if(atoms.empty())return;
    snapshot.numTheoryAtoms=atoms.size();snapshot.numVars=d_var_info.size()-1;
    const std::string& formula=d_proxy->steerInputFormula();
    snapshot.formulaSummary=formula;
    if(control&&!recordTimeOnlyControlReady(nowNs(),safe,atoms.size(),"cadical_cdclt",this,d_stallEpoch,d_stallIdentityGeneration,snapshot.logic.c_str(),observedGate.reason.c_str(),observedGate.eligible))return;
    if(timeoutRiskConfigured()&&!recordTimeoutRiskReady(nowNs(),safe,atoms.size(),"cadical_cdclt",this,d_stallEpoch,d_stallIdentityGeneration))return;
    if(controlShadow)return;
    int expected=0;
    if(queryCallFloorEnabled()&&!queryCallFloorAllows(nowNs()))return;
    if(control&&!timeOnlyControlDue(nowNs()))return;
    if(timeoutRiskConfigured()&&!timeoutRiskFinalAdmission(nowNs()))return;
    if(!state->attempted.compare_exchange_strong(expected,1))return;
    if(::steersmt::native_context::parse(std::getenv("CVC5_STEER_NATIVE_CONTEXT")).enabled) {
      namespace nc=::steersmt::native_context;
      auto& context=snapshot.nativeContext;
      context.requested=true;context.backend=nc::Backend::CaDiCaLCdclt;
      context.atomMetadataAvailable=true;context.clauseContextAvailable=false;
      context.allowedAtomCount=atoms.size();
      const auto append=[&](const std::string& text,nc::AtomList list,size_t index) {
        if(context.atoms.size()>=nc::maxAtoms)return;
        const auto found=atoms.find(text);if(found==atoms.end())return;
        const int variable=found->second;
        nc::AtomMetadata metadata;metadata.list=list;metadata.index=index;
        metadata.nativeVariable=variable;
        if(variable>0&&size_t(variable)<d_var_info.size())
          metadata.introScope=d_var_info[size_t(variable)].level_intro;
        const auto actual=d_solver.steer_literal_snapshot(variable);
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
    if(state->originalStderr>=0)dup2(state->originalStderr,STDERR_FILENO);
    auto request=std::make_shared<PendingSteerRequest>();
    request->atoms=atoms;request->epoch=d_stallEpoch;request->started=nowNs();
    request->generation=frontendGeneration();
    const auto defaultAtom=atoms.begin()->first;
    std::cout.flush();std::cerr.flush();fflush(nullptr);
    std::optional<CadicalPartialSearch> helperBefore;
    if(stub) {
      helperBefore=partialSearch();
      emitCadicalPartialSearch("PREFORK_SEARCH","helper_start",this,d_stallEpoch,frontendGeneration(),*helperBefore);
    }
    const bool started=startClaimedRequest(request->transport,snapshot,formula,defaultAtom);
    if(stub) {
      const auto after=partialSearch();
      emitCadicalPartialSearch("PRESERVED_SEARCH","helper_start",this,d_stallEpoch,frontendGeneration(),*helperBefore,&after);
      if(!sameCadicalPartialSearch(*helperBefore,after))rejectCadicalPartialSearch("helper_start");
    }
    if(!started) {
      response.apiError=true;metrics(0,response,"helper_start_failed",0);return;
    }
    request->attributionHelperPid=request->transport.helperPid();
    attributionHelperPid=request->attributionHelperPid;
    trace(ac::Event::HELPER_SPAWN);
    emit("[steersmt] GATE kind="+std::string(control?"time_only_control":(gate.reason=="sparse_nia_low_conflicts_high_decisions_v1"?"sparse_nia_low_conflicts_high_decisions_v1":(gate.reason=="sparse_lia_aggregate_v2"
         ?"sparse_lia_aggregate_v2":"dynamic_stall")))+" elapsed="+std::to_string(elapsed)
        +" atoms="+std::to_string(atoms.size())+" conflicts="+std::to_string(current.conflicts)
        +" forced_offline="+(forced?"1":"0"));
    emit("[steersmt] ASYNC_REQUEST helper_pid="+std::to_string(request->transport.helperPid())
        +" native_continues=1 one_shot=1 real_api="+std::to_string(calls));
    metrics(0,response,stub?"offline_request_pending":"api_in_progress",calls);
    d_pendingSteer=std::move(request);return;
  }
  std::vector<std::vector<int>> candidates;
  std::set<std::vector<int>> seen;
  size_t rejected=0;
  const auto candidateBudget=(response.valid&&!response.apiError)
      ?::cvc5::internal::prop::steer::candidatebudget::read()
      : ::cvc5::internal::prop::steer::candidatebudget::Settings{};
  if(response.valid&&!response.apiError&&candidateBudget.valid)for(const auto& lemma:response.lemmas) {
    auto candidate=clause(lemma.clause,atoms);
    if(candidate.empty()){++rejected;continue;}
    auto key=candidate;std::sort(key.begin(),key.end());
    if(key.size()==1)key[0]=std::abs(key[0]);
    if(!seen.insert(key).second){++rejected;continue;}
    candidates.push_back(std::move(candidate));
    trace(ac::Event::CANDIDATE_ACCEPTED,int(candidates.size()-1));
    if(candidates.size()==candidateBudget.limit)break;
  }
  ::cvc5::internal::prop::steer::candidatebudget::report(candidateBudget,candidates.size(),"cadical_cdclt");
  metrics(latency,response,candidates.empty()?"no_accepted_candidate":"awaiting_fork_verdict",calls,rejected);
  if(candidates.empty())return;
  emitAcceptedCandidates(candidates,atoms,"cdclt");
  std::cout.flush();std::cerr.flush();fflush(nullptr);
  std::optional<CadicalPartialSearch> unguidedBefore;
  if(stub) {
    unguidedBefore=partialSearch();
    emitCadicalPartialSearch("PREFORK_SEARCH","unguided_fork",this,d_stallEpoch,frontendGeneration(),*unguidedBefore);
  }
  namespace jc=::steersmt::jointcover;
  const bool joint=jc::enabled();
  namespace gb=::steersmt::guided_budget;
  const auto cap=joint ? gb::Limit{} : gb::Limit::configured();
  const bool guarded=joint || static_cast<bool>(cap);
  jc::Plan jointPlan;
  if(joint) {
    const auto stage=stageBudgetSnapshot();
    jointPlan=jc::makePlan(candidates,jc::Scope{uint64_t(getpid()),
      reinterpret_cast<uintptr_t>(this),d_stallEpoch,frontendGeneration(),
      stage.strategy_id,jc::Backend::CadicalCdclt});
    if(!jointPlan.valid){metrics(latency,response,"invalid_joint_cover_plan_parent_resume",calls,rejected);return;}
    jc::emitPlan(jointPlan,"cadical_cdclt");
  }
  jc::Ledger jointLedger(jointPlan);
  std::optional<JointSignalMask> jointMask;
  if(guarded) {
    jointMask.emplace();
    if(!jointMask->valid) {
      const char* reason=joint ? "joint_fork_process_contract_rejected"
                               : "guided_verify_fork_process_contract_rejected";
      metrics(latency,response,reason,calls,rejected);
      return;
    }
  }
  std::vector<Child> children;
  if(guarded)children.reserve(joint ? jc::maxBranches : 1+candidates.size()*2);
  static_assert(std::is_nothrow_move_constructible<Child>::value);
  static_assert(std::is_nothrow_default_constructible<std::string>::value);
  std::optional<JointChildrenOwner> jointOwner;
  if(guarded)jointOwner.emplace(children,getpid());
  std::optional<lh::Channel> handoff;
  std::optional<lh::LiteralPlan> handoffPlan;
  if (!joint && lh::enabled() && current_user_level() == 0 && jointForkSafe()) {
    const auto& scope = lh::nativeState();
    if (scope.token != 0 && scope.context == this) {
      handoffPlan = lh::makePlan(candidates, currentAtomId);
      if (handoffPlan) {
        handoff.emplace(scope.token);
        if (!handoff->open()) handoff.reset();
      }
    }
  }
  trace(ac::Event::PREFORK);
  for(int branch=-1;branch<(joint?int(jointPlan.clause_count+1):int(candidates.size()*2));++branch) {
    if(joint&&(!jointForkSafe()||effectiveRemainingSeconds()<60))break;
    const auto jointBranch=joint?jointPlan.branch(size_t(branch+1)):jc::Branch{};
    const int candidateId=joint?jointBranch.candidate:(branch<0?-1:branch/2);
    const bool negative=joint?jointBranch.role==jc::Role::Negative:(branch>=0&&branch%2==1);
    FILE* tmp=tmpfile();
    if(!tmp) {
      if(branch<0&&handoff) handoff->close();
      if(guarded&&branch<0)break;
      continue;
    }
    int fd=dup(fileno(tmp));fclose(tmp);
    if(fd<0) {
      if(branch<0&&handoff) handoff->close();
      if(guarded&&branch<0)break;
      continue;
    }
    auto authority = branch>=0&&handoff&&handoff->open()
        ? lh::GuidedProofAuthority::create() : std::nullopt;
    pid_t parent=getpid();
    const auto window=cap && branch>=0 ? cap.start(true) : gb::Window{};
    pid_t pid=fork();
    if(pid==0) {
      const int deathGuard=prctl(PR_SET_PDEATHSIG,SIGKILL);
      if(((guarded||(handoff&&handoff->open()))&&deathGuard!=0)||getppid()!=parent)_exit(1);
      for(auto& c:children) {
        close(c.fd);
        c.authority.reset();
      }
      if(dup2(fd,STDOUT_FILENO)<0)_exit(1);close(fd);
      if (handoff && handoff->open()) {
        auto& scope = lh::nativeState();
        if (branch < 0) {
          if (handoff->adopt(lh::Role::Unguided) == lh::Status::Ok) {
            scope.receiver.emplace(std::move(*handoff));
            scope.plan.emplace(std::move(*handoffPlan));
          }
        } else {
          handoff->close();
          try {
            // To check the branch SAT, use the assigned side. A negative
            // assignment is the same clause shape as a positive refutation.
            const auto assigned = negative ? lh::RefutedSide::Positive : lh::RefutedSide::Negative;
            if (!lh::mapRefutation(candidates[candidateId], assigned, scope.mustHoldOnSat))
              _exit(1);
            if (authority) {
              authority->adoptGuidedChild();
              scope.guidedAuthority.emplace(std::move(*authority));
            }
          } catch (...) {
            std::cout << "unknown" << std::endl;
            _exit(1);
          }
        }
      }
      if(stub&&branch<0) {
        const auto after=partialSearch();
        emitCadicalPartialSearch("PRESERVED_SEARCH","unguided_fork",this,d_stallEpoch,frontendGeneration(),*unguidedBefore,&after);
        if(!sameCadicalPartialSearch(*unguidedBefore,after))rejectCadicalPartialSearch("unguided_fork");
      }
      if(branch>=0) {
        splitChild=true;
        if(joint) {
          if(!jc::activate(jointPlan,jointBranch))rejectJointChild("invalid_branch_assignment");
          try {
            if(jointBranch.role==jc::Role::JointPositive) {
              for(size_t c=0;c<jointPlan.clause_count;++c) {
                SatClause added;for(size_t i=0;i<jointPlan.clauses[c].size;++i) {
                  const int literal=jointPlan.clauses[c].literals[i];
                  added.emplace_back(std::abs(literal),literal<0);
                }
                add_clause(added);
              }
            } else for(int literal:candidates[size_t(candidateId)])
              add_clause(SatClause{SatLiteral(std::abs(literal),literal>0)});
            jc::childAssignment().installed=true;
          } catch(...) {rejectJointChild("permanent_constraint_exception");}
        } else {
        const auto& candidate=candidates[branch/2];
        if(branch%2==0) {
          SatClause added;for(int lit:candidate)added.emplace_back(std::abs(lit),lit<0);
          add_clause(added);
        } else {
          for(int lit:candidate)add_clause(SatClause{SatLiteral(std::abs(lit),lit>0)});
        }
        }
      }
      if(joint)jc::emitBranch(jointPlan,jointBranch,branch>=0);
      std::ostringstream forkLine;
      forkLine<<"[steersmt] FORK branch="<<branch<<" candidate="<<(joint?candidateId:(branch<0?-1:branch/2))
        <<" side="<<(joint?jc::roleName(jointBranch.role):(branch<0?"unguided":branch%2?"negative":"positive"))
        <<" permanent_external_clauses="<<(branch>=0?1:0);
      emit(forkLine.str());
      if(stub && !std::strcmp(env("CVC5_STEER_STUB_ALL_UNKNOWN"),"1")) {
        std::cout<<"unknown"<<std::endl;_exit(1);
      }
      if(stub && (branch<0 || (joint?!negative:branch%2==0))) {
        // Fixture-only scheduling allows both guided halves to finish first.
        unsigned delay=std::strtoul(env(branch<0?"CVC5_STEER_STUB_UNGUIDED_DELAY_MS":"CVC5_STEER_STUB_POSITIVE_DELAY_MS","0"),nullptr,10);
        if(delay>5000)delay=5000;
        std::this_thread::sleep_for(std::chrono::milliseconds(delay));
      }
      return; // Continue exactly this native solver/portfolio stage.
    }
    if (branch<0 && handoff) {
      if (pid>0) (void)handoff->adopt(lh::Role::Parent);
      else handoff->close();
    }
    if(pid<0){close(fd);if(guarded&&branch<0)break;continue;}
    if(authority) authority->adoptCoordinator(pid);
    children.push_back({pid,fd,candidateId,negative,false,{},std::move(authority),window});
    trace(ac::Event::BRANCH_START,candidateId,negative,pid);
  }
  if(children.empty()){metrics(latency,response,"fork_failed_unguided_continues",calls,rejected);return;}
  while(true) {
    size_t pending=0;std::string verdict,winner;
    std::array<bool,6> proved{};
    for(auto& c:children) {
      if(c.done)continue;
      int status=0;pid_t r=waitpid(c.pid,&status,WNOHANG);
      if(r==0) {
        if(cap && c.candidate>=0 && c.verifyWindow.requestCancellationAfterPoll(r)) {
          // A blocked SIGCHLD in this single-threaded owner keeps this exact
          // child unreaped even if it has exited since the poll.
          const bool signaled=kill(c.pid,SIGKILL)==0;
          reportGuidedVerificationCancellation(c,signaled ? 0 : errno);
        }
        ++pending;
        continue;
      }
      if(r<0&&errno==EINTR){++pending;continue;}
      c.done=true;
      if(r>0&&WIFEXITED(status)) {
        const auto reported=readVerdict(c.fd);
        if(WEXITSTATUS(status)==0||(WEXITSTATUS(status)==1&&reported=="unknown"))c.verdict=reported;
      }
      trace(ac::Event::BRANCH_RESULT,c.candidate,c.negative,c.pid,c.verdict,r>0?status:-1);
      std::ostringstream resultLine;
      resultLine<<"[steersmt] BRANCH_RESULT candidate="<<c.candidate<<" negative="<<c.negative
        <<" verdict="<<(c.verdict.empty()?"error":c.verdict)<<" wait_status="<<status;
      emit(resultLine.str());
      if (c.authority && c.candidate >= 0 && c.candidate < 3
          && c.authority->confirm(r,status,c.verdict)) {
        // False index parity is a negative refutation; true is positive.
        proved[c.candidate*2 + (c.negative ? 0 : 1)] = true;
      }
      if(joint) {
        const auto slot=jointPlan.slot(c.candidate,c.negative);
        (void)jointLedger.record(slot,jointPlan,jc::parseVerdict(c.verdict.c_str()),
          r>0&&WIFEXITED(status)&&WEXITSTATUS(status)==0);
        const auto reduced=jointLedger.reduce();
        if(reduced!=jc::Verdict::Unknown){verdict=reduced==jc::Verdict::Sat?"sat":"unsat";
          winner=reduced==jc::Verdict::Sat?(c.candidate==-1?"unguided_sat":c.candidate==-2?"joint_positive_sat":"joint_negative_sat_candidate_"+std::to_string(c.candidate))
            :(jointLedger.results[0]==jc::Verdict::Unsat?"unguided_unsat":"joint_cover_complete_unsat");break;}
      } else {
      if(c.verdict=="sat") {verdict="sat";winner=c.candidate<0?"unguided_sat":c.negative?"negative_sat":"positive_sat";break;}
      if(c.verdict=="unsat"&&c.candidate<0){verdict="unsat";winner="unguided_unsat";break;}
      }
    }
    if(!joint&&verdict.empty())for(size_t candidate=0;candidate<candidates.size();++candidate) {
      bool positive=false,negative=false;
      for(const auto& c:children)if(c.candidate==int(candidate)&&c.verdict=="unsat") {
        if(c.negative)negative=true;else positive=true;
      }
      if(positive&&negative){verdict="unsat";winner="paired_unsat_candidate_"+std::to_string(candidate);break;}
    }
    if(joint&&!verdict.empty())jc::emitReduction(jointLedger,jointLedger.reduce());
    if (handoff && handoff->open() && verdict.empty() && pending && effectiveRemainingSeconds() > 0) {
      for (size_t index = 0; index < proved.size(); ++index) {
        if (!proved[index]) continue;
        const auto side = index % 2 ? lh::RefutedSide::Positive : lh::RefutedSide::Negative;
        const auto sent = handoff->report(handoff->scope(), index / 2, side);
        if (sent == lh::Status::PeerClosed || sent == lh::Status::SystemError) {
          handoff->close();
          break;
        }
        if (sent == lh::Status::Ok) {
          ac::emitCurrent(ac::Event::LEMMA_SENT, int(index / 2),
                side == lh::RefutedSide::Negative ? ac::Side::Negative : ac::Side::Positive,
                handoff->scope());
          emitEvent("[steersmt-lemma-handoff] SENT scope=" + std::to_string(handoff->scope())
                    + " candidate=" + std::to_string(index / 2)
                    + " refuted_side=" + (side == lh::RefutedSide::Negative ? "neg" : "pos")
                    + " monotonic_ns=" + std::to_string(nowNs()));
        }
      }
    }
    if(!verdict.empty()) {
      cleanup(children);if(cap)children.clear();metrics(latency,response,winner,calls,rejected);
      std::cout<<verdict<<std::endl;
      _exit(0); // Native outer portfolio requires STATUS_SOLVED=0, not SAT codes.
    }
    if(!pending||(joint&&effectiveRemainingSeconds()<=0)) {
      cleanup(children);if(guarded)children.clear();metrics(latency,response,"all_branches_inconclusive",calls,rejected);
      if(joint)return; // Original coordinated parent has never received a split.
      std::cout<<"unknown"<<std::endl;_exit(1);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
}
}
