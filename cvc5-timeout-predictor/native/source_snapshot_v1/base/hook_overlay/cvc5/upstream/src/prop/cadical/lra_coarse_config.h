// V23 opt-in and real typed native-source adapter. No solver mutation or heap.
#ifndef STEERSMT_LRA_COARSE_CONFIG_V23_H
#define STEERSMT_LRA_COARSE_CONFIG_V23_H
#include "lra_coarse_candidate.h"
#include <cstdlib>
#include <cstring>
namespace steersmt::lracoarsehost {
struct Settings {
  bool valid=true,enabled=false,environment_override=false;
  bool late_profile_valid=true,late_profile=false,late_environment_override=false;
};
template<class Get> Settings load(Get get) noexcept {
  Settings out;
  if(const char* raw=get("CVC5_STEER_LRA_COARSE_WINDOWS")) {
    out.environment_override=true;
    if(!std::strcmp(raw,"0"))out.enabled=false;
    else if(!std::strcmp(raw,"1"))out.enabled=true;
    else out.valid=false;
  }
  if(const char* raw=get("CVC5_STEER_LRA_LATE40_PROFILE")) {
    out.late_environment_override=true;
    if(!std::strcmp(raw,"0"))out.late_profile=false;
    else if(!std::strcmp(raw,"1"))out.late_profile=true;
    else out.late_profile_valid=false;
  }
  return out;
}
inline lracoarse::Profile selectedProfile(const Settings& config) noexcept {
  return config.late_profile?lracoarse::Profile::Late40:lracoarse::Profile::Legacy;
}
template<class Floor> bool lateProfileRequirements(const Settings& config,
    const char* originalLogic,const Floor& floor) noexcept {
  if(!config.late_profile)return config.late_profile_valid;
  return config.valid&&config.late_profile_valid&&config.enabled&&originalLogic
      &&!std::strcmp(originalLogic,"QF_LRA")&&floor.valid
      &&floor.explicit_environment&&!floor.beyond_nanosecond_range
      &&floor.nanoseconds==300000000000ULL;
}
inline const Settings& settings() {
  static const Settings out=load([](const char* key){return std::getenv(key);});
  return out;
}
template<class Config> bool compatibleLegacy(const Config& c) noexcept {
  // The validated pure module is fixed, not an alternative interpretation of
  // arbitrary legacy settings. Reject mismatches before Shared initialization.
  return c.window_s==20&&c.sample_period_s==.25&&c.max_sample_gap_s==2
    &&c.warmup_s==120&&c.min_reference_conflicts==32&&c.conflict_rate_ratio==.25
    &&c.decision_rate_ratio==.25&&c.repeated_trail_fraction==.8&&c.min_trail_samples==8
    &&c.request_timeout_s==30&&c.min_branch_budget_s==60&&c.require_cpu_time;
}
inline bool supportsNative(const char* frontend,const char* logic) noexcept {
  return frontend&&logic&&!std::strcmp(frontend,"minisat_cdclt")
    &&(!std::strcmp(logic,"QF_LRA")||!std::strcmp(logic,"QF_LIRA"));
}
// Instantiated in production with real SearchSample and StageBudgetSnapshot;
// standalone HostTypedSourceShim uses those same public types, never fake native
// counters. Scalar placeholders are accepted only with their presence bits.
template<class Sample,class Budget>
lracoarse::Observation fromNative(const Sample& sample,uint64_t pid,
    const char* frontend,const char* nativeLogic,uintptr_t context,uint64_t epoch,
    uint64_t generation,bool originalLra,bool identityBound,bool admitted,
    bool nativeActive,bool safe,uint64_t usableAtoms,const Budget& budget,
    double queryElapsed,bool globallyClaimed,bool priorEligible,uint64_t sequence) noexcept {
  namespace lra=lracoarse;
  lra::Observation o{};
  o.identity={pid,context,epoch,generation,budget.strategy_id,
    frontend&&!std::strcmp(frontend,"minisat_cdclt")?lra::Frontend::MiniSatSmt:lra::Frontend::Unsupported,
    nativeLogic&&!std::strcmp(nativeLogic,"QF_LRA")?lra::Logic::QfLra:
      (nativeLogic&&!std::strcmp(nativeLogic,"QF_LIRA")?lra::Logic::QfLira:lra::Logic::Unsupported),
    budget.stage_kind=="finite"?lra::Stage::Finite:(budget.stage_kind=="unbounded"?lra::Stage::Unbounded:lra::Stage::Unknown)};
  o.wall_ns=sample.monotonic_ns;o.known=lra::Wall|lra::Atoms|lra::Safe;
  if(sample.process_cpu_ns){o.cpu_ns=*sample.process_cpu_ns;o.known|=lra::CPU;}
  if(sample.conflicts){o.conflicts=*sample.conflicts;o.known|=lra::Conflicts;}
  if(sample.decisions){o.decisions=*sample.decisions;o.known|=lra::Decisions;}
  if(sample.propagations){o.propagations=*sample.propagations;o.known|=lra::Propagation;}
  if(sample.observed_trail_hash&&sample.observed_trail_size) {
    o.trail_hash=*sample.observed_trail_hash;o.trail_size=*sample.observed_trail_size;o.known|=lra::Trail;
  }
  o.atoms=usableAtoms;o.source_line=sequence;o.elapsed_s=queryElapsed;
  o.global_remaining_s=budget.global_remaining_s;o.effective_remaining_s=budget.effective_remaining_s;
  o.stage_remaining_present=bool(budget.stage_remaining_s);
  if(budget.stage_remaining_s)o.stage_remaining_s=*budget.stage_remaining_s;
  o.original_lra=originalLra;o.schema_supported=frontend&&!std::strcmp(frontend,"minisat_cdclt");
  o.admission_known=true;o.evaluated=true;o.admitted=admitted;o.native_available=nativeActive;
  o.identity_bound=identityBound&&sample.epoch==epoch;o.safe=safe;
  o.global_claim_known=true;o.globally_claimed=globallyClaimed;
  o.legacy_known=true;o.legacy_eligible=priorEligible;return o;
}
}
#endif
