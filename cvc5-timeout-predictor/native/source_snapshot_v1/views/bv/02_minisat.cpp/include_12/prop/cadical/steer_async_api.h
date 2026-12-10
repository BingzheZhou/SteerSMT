// Shared CDCLT/eager-BV contract; implemented by the single steer_hook.cpp.
// This declaration is for the next integrated revision, not shadow/profile v1.
#ifndef CVC5_PROP_CADICAL_STEER_ASYNC_API_H
#define CVC5_PROP_CADICAL_STEER_ASYNC_API_H
#include <cstddef>
#include <cstdint>
#include <optional>
#include <map>
#include <vector>
#include <string>
namespace steersmt::timeoutprobe { struct Sample; }
namespace steersmt { class AsyncForkRequest; struct StallConfig; struct SparseLiaObservation; struct SparseLiaDecision; struct SearchSample; }
namespace z3llm { struct SolverSnapshot; struct LLMResponse; }
namespace cvc5::internal::prop::steer {
__attribute__((visibility("default"))) bool enabled();
bool asyncEnabled();
bool offlineStub();
bool requestClaimed();
// Whole-query calibrated risk replaces legacy eligibility while configured.
// collect is observation-only even if the surrounding mode is misconfigured.
bool timeoutRiskConfigured();
void publishTimeoutRiskSample(const ::steersmt::timeoutprobe::Sample& sample);
bool timeoutRiskDue(uint64_t monotonicNow);
bool timeoutRiskPoolAttempt(uint64_t monotonicNow,bool safe,const char* frontend,
    const void* context,uint64_t epoch,uint64_t generation);
bool recordTimeoutRiskReady(uint64_t monotonicNow,bool safe,size_t allowedAtoms,
    const char* frontend,const void* context,uint64_t epoch,uint64_t generation);

// Extra whole-query time floor; no progress-window or native-state mutation.
bool queryCallFloorEnabled();
bool queryCallFloorAllows(uint64_t monotonicNow);
// Experimental whole-query timer control replaces request eligibility only.
bool timeOnlyControlEnabled();
bool timeOnlyControlClockReached(uint64_t monotonicNow);
bool timeOnlyControlDue(uint64_t monotonicNow);
bool timeOnlyControlShadowRecorded();
bool timeOnlyControlPoolAttempt(uint64_t monotonicNow,bool safe,const char* frontend,
    const void* context,uint64_t epoch,uint64_t generation);
bool recordTimeOnlyControlReady(uint64_t monotonicNow,bool safe,size_t allowedAtoms,
    const char* frontend,const void* context,uint64_t epoch,uint64_t generation,
    const char* nativeLogic,const char* legacyReason,bool legacyEligible);
// Process-shared CAS: all native portfolio stages/frontends together get one.
bool tryClaimRequest();
// Gate-only v5: explicit inactive/frontend/solve transitions clear sparse history.
void invalidateSparseLiaHistory(const char* reason="inactive_frontend");
// A process has one active search identity. A->B->A and fork cannot revive history.
uint64_t enterFrontend(const char* frontend,const void* context,uint64_t epoch,uint64_t timestamp);
uint64_t frontendGeneration();
::steersmt::SparseLiaDecision observeSparseNative(const ::steersmt::SparseLiaObservation& sample);
uint64_t sparseSequence();
uint64_t queryStartNs();
double globalBudgetSeconds();
struct StageBudgetSnapshot {
  double global_remaining_s=0;
  std::optional<double> stage_remaining_s;
  double effective_remaining_s=0;
  int64_t strategy_id=-1;
  // not_reported is missing, not an invented infinite timeout. unbounded is
  // only recorded when the native portfolio explicitly has no stage timer.
  std::string stage_kind="not_reported";
};
StageBudgetSnapshot stageBudgetSnapshot();
double effectiveRemainingSeconds();
// UNMEASURED V20 opt-ins. No public/native class layout or shared CAS changes.
bool sparseNiaEnabled();
bool focusSnapshotEnabled();
// V23 opt-in; no public/native class layout changes. Default0 short-circuits.
bool lraCoarseEnabled();
bool observeLraCoarseNative(const ::steersmt::SearchSample& sample,
    const char* frontend,const char* nativeLogic,const void* context,
    uint64_t epoch,uint64_t generation,bool admitted,bool nativeActive,bool safe,
    uint64_t usableAtoms,const StageBudgetSnapshot& budget,double queryElapsed,
    bool priorEligible);
bool observeSparseNiaNative(const ::steersmt::SearchSample& sample,
    const char* frontend,const char* nativeLogic,const void* context,
    uint64_t epoch,uint64_t generation,bool admitted,bool nativeActive,bool safe,
    uint64_t usableAtoms,const StageBudgetSnapshot& budget,double queryElapsed,
    bool priorEligible);
void reportFocusSnapshotProvenance(bool nativeVsidsApplied,bool activityAvailable,
    std::optional<size_t> eligibleVariablePool,size_t renderedCandidatesSeen,size_t assigned,
    size_t unassigned,size_t invalidScores,size_t selectedScores);
// Per-process metadata only; called at the original portfolio worker entry.
__attribute__((visibility("default"))) void notePortfolioStage(uint64_t strategyIndex,double timeoutMs,uint64_t beforeForkNs);
__attribute__((visibility("default"))) void noteUnboundedStage(int64_t strategyIndex=-1);
__attribute__((visibility("default"))) int telemetryFd();
const ::steersmt::StallConfig& stallConfig();
void emitEvent(const std::string& line);
void reportRequestMetrics(double latency,const z3llm::LLMResponse& response,
                          const std::string& winner,unsigned calls=1,
                          size_t rejected=0);
// Caller must have won tryClaimRequest, prepared an AST-only snapshot and
// identical allowed-atom map, and proved a native safe point/remaining budget.
// The common implementation starts AsyncForkRequest; only its child calls HTTP.
// Returns false on invalid model/endpoint/key, or failure to start the helper.
// The one-shot claim remains spent on every failure. No fallback HTTP route.
bool startClaimedRequest(::steersmt::AsyncForkRequest& transport,
                         const z3llm::SolverSnapshot& snapshot,
                         const std::string& astFormula,
                         const std::string& defaultStubAtom);
// Branch truth/return-status handling is shared with the existing CLI hook.
void markGuidedChild();
void emitAcceptedCandidates(const std::vector<std::vector<int>>& candidates,
                            const std::map<std::string,int>& allowed,
                            const std::string& pipeline);
}
#endif
