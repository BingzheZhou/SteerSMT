/* LLM client used by the Z3 host. */


#ifndef CVC5__PROP__LLM_CLIENT_H
#define CVC5__PROP__LLM_CLIENT_H

#include <curl/curl.h>

#include <deque>
#include <iomanip>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "native_context.h"

namespace z3llm {


/* ======================================================================== */
/*  Data structures for LLM I/O                                             */
/* ======================================================================== */

/** A single decision suggestion from the LLM. */
struct LLMDecisionSuggestion
{
  std::string atom;  // theory atom as string, e.g. "(> x 0)"
  bool value;        // suggested truth value
  std::string reason;
};

/** A single lemma (clause) suggestion from the LLM. */
struct LLMLemmaSuggestion
{
  std::string clause;  // SMT-LIB style, e.g. "(or (> x 0) (> y 3))"
  std::string reason;
};

/** A phase suggestion: prefer a variable's polarity without forcing it. */
struct LLMPhaseSuggestion
{
  std::string atom;
  bool phase;  // preferred polarity
};

/** Complete LLM response. */
struct LLMResponse
{
  std::string analysis;  // diagnostic text (fed back to next LLM call)
  std::vector<LLMDecisionSuggestion> decisions;
  std::vector<LLMLemmaSuggestion> lemmas;
  std::vector<LLMPhaseSuggestion> phases;  // soft phase preferences
  bool suggestRestart = false;  // LLM recommends a restart
  std::vector<std::string> priorityVars;  // vars to bump in VSIDS
  bool valid = false;
  // Transport-level failure: stop retrying this instance.
  bool apiError = false;
  std::string errorReason;
  // Prompt/completion token counts from API usage block.
  std::string responseModel;
  bool usageKnown = false;
  size_t promptTokens = 0;
  size_t completionTokens = 0;
};

/** Solver state snapshot sent to the LLM. */
struct SolverSnapshot
{
  // A. Static: formula info
  std::string logic;           // e.g. "QF_LIA"
  std::string formulaSummary;  // full formula or summarized version
  size_t numVars = 0;
  size_t numClauses = 0;
  size_t numTheoryAtoms = 0;

  // B. Heuristic state
  std::vector<std::pair<std::string, double>> vsidsTopK;  // (atom, score)
  std::vector<std::pair<std::string, int>> learnedClausesTopK;  // (clause, LBD)

  // C. Dynamic runtime trace
  std::vector<std::string> recentConflicts;     // recent conflict clauses
  std::vector<std::string> recentPropagations;  // recent propagation chains
  std::map<std::string, int> conflictVarFreq;   // atom -> conflict frequency
  double avgBacktrackDepth = 0.0;

  // D. Current partial assignment
  std::vector<std::pair<std::string, bool>> currentAssignment;  // (atom, value)

  // D2. Unassigned theory atoms (candidates for decisions)
  std::vector<std::string> unassignedAtoms;

  // E. Native statistics (unavailable counters must not be fabricated as zero).
  bool nativeCountersAvailable = true;
  bool nativeClauseCountAvailable = false;
  bool nativeRestartCountAvailable = true;
  size_t totalConflicts = 0;
  size_t totalRestarts = 0;
  size_t totalDecisions = 0;
  std::optional<size_t> nativeDecisionDepth;
  std::optional<double> effectiveRemainingSeconds;
  std::string guidanceGateReason;
  double elapsedSeconds = 0.0;
  double avgLBD = 0.0;

  // F. Feedback on previous LLM suggestions (for learning)
  struct PreviousDecisionFeedback
  {
    std::string atom;
    bool value;
    size_t survivalConflicts;  // how long it survived before backtrack
    bool wasUseful;            // survived > 1000 conflicts
  };
  std::vector<PreviousDecisionFeedback> previousFeedback;

  // G. Lemmas from the previous LLM call that failed entailment verification.
  // The verifier ran (F ∧ ¬L) and found a counter-example (sat) or timed out
  // before proving unsat. We feed these back so the LLM can avoid repeating
  // unsound patterns.
  struct RejectedLemmaFeedback
  {
    std::string clause;        // the lemma text that was rejected
    std::string reason;        // "counterexample" or "timeout"
    std::string counterModel;  // optional short model snippet
  };
  std::vector<RejectedLemmaFeedback> rejectedLemmas;

  // H. Optional actual native context at the single post-gate request.
  // This is not a learned-LBD, conflict-history, or precise theory-origin log.
  ::steersmt::native_context::Snapshot nativeContext;
};

/* ======================================================================== */
/*  StuckDetector                                                           */
/* ======================================================================== */

/** Fires when search has stalled and LLM call cost < expected benefit. */
class StuckDetector
{
 public:
  StuckDetector();

  /** Update stats on each conflict. */
  void notifyConflict(const std::vector<int>& conflictVars);

  /** Update stats on backtrack. */
  void notifyBacktrack(size_t fromLevel, size_t toLevel);

  /** Update stats on restart. */
  void notifyRestart();

  /** Record a learned clause's LBD. */
  void notifyLearnedClause(int lbd);

  /** Record a phase flip for a variable. */
  void notifyPhaseFlip(int var);

  /** Set total time budget in seconds. */
  void setTimeBudget(double seconds);

  /** Set elapsed time. */
  void setElapsed(double seconds);

  /**
   * Update assignment coverage: how many theory atoms are assigned
   * out of total. Called periodically from cb_propagate.
   */
  void updateAssignmentCoverage(size_t assignedAtoms, size_t totalAtoms,
                                size_t maxDecisionLevel);

  /** Check if solver is stuck (progress-based + cost-aware). */
  bool isStuck() const;

  /** Notify that LLM was just called (reset interval counter). */
  void notifyLLMCalled();

  /** Set average LLM call duration (for cost estimation). */
  void setAvgLLMCallDuration(double seconds);

  // Accessors for building SolverSnapshot
  size_t getConflictCount() const { return d_totalConflicts; }
  size_t getRestartCount() const { return d_totalRestarts; }
  double getAvgLBD() const;
  double getAvgBacktrackDepth() const;
  const std::map<int, int>& getConflictVarFreq() const
  {
    return d_conflictVarFreq;
  }

  // Configuration
  size_t d_minConflictsBeforeLLM = 500;
  size_t d_minIntervalConflicts = 1000;

  // Ablation flags: which checks are enabled
  bool d_useProgressCheck = true;   // assignment coverage stall check
  bool d_useCostBenefit = true;     // cost-benefit analysis

 private:
  // Conflict rate tracking (sliding window)
  static constexpr size_t WINDOW_SIZE = 200;
  std::deque<double> d_conflictTimestamps;
  bool conflictRateStalling() const;

  // LBD tracking
  std::deque<int> d_recentLBDs;
  double d_globalLBDSum = 0.0;
  size_t d_globalLBDCount = 0;
  bool lbdDegrading() const;

  // Conflict variable concentration
  std::map<int, int> d_conflictVarFreq;
  size_t d_totalConflictLits = 0;
  bool conflictVarConcentrated() const;

  // Backtrack depth
  std::deque<double> d_recentBacktrackDepths;
  bool shallowBacktracking() const;

  // Phase flips
  std::map<int, int> d_phaseFlipCount;
  bool highPhaseFlipRate() const;

  // ===== NEW: Progress tracking =====

  /** Assignment coverage snapshots: (conflicts, coverage_ratio, max_level) */
  struct ProgressSnapshot
  {
    size_t conflicts;
    double coverageRatio;  // assignedAtoms / totalAtoms
    size_t maxDecisionLevel;
  };
  std::deque<ProgressSnapshot> d_progressHistory;
  static constexpr size_t PROGRESS_WINDOW = 10;

  /**
   * Check if assignment coverage is stalled:
   * compare coverage ratio now vs PROGRESS_WINDOW snapshots ago.
   * If no growth over many conflicts, search is not making progress.
   */
  bool progressStalled() const;

  // ===== NEW: Cost-benefit analysis =====

  /** Estimated seconds per LLM call (updated after each call). */
  double d_avgLLMCallDuration = 20.0;

  /** Current conflict rate (conflicts per second). */
  double getCurrentConflictRate() const;

  /**
   * Cost-benefit check: is it worth pausing the solver?
   * Cost = conflicts we'd lose during LLM call time
   * Benefit estimated from previous LLM call effectiveness
   */
  bool costBenefitPositive() const;

  /** Track how effective previous LLM calls were. */
  double d_avgLLMSurvival = 0.0;  // avg conflicts LLM decisions survived
  int d_llmDecisionsTotal = 0;
  void updateLLMEffectiveness(double avgSurvival);

  // Global counters
  size_t d_totalConflicts = 0;
  size_t d_totalRestarts = 0;
  size_t d_conflictsSinceLastLLM = 0;
  double d_timeBudget = 300.0;  // default 5 min
  double d_elapsed = 0.0;
  int d_llmCallCount = 0;

  friend class CadicalPropagator;
};

/* ======================================================================== */
/*  LLMClient                                                               */
/* ======================================================================== */

class LLMClient
{
 public:
  LLMClient();
  ~LLMClient();

  /** Configure the client. */
  void setApiKey(const std::string& key);
  void setEndpoint(const std::string& endpoint);
  void setModel(const std::string& model) { d_model = model; }
  void setTimeout(long timeoutMs);
  void setEnabled(bool enabled);
  bool isEnabled() const { return d_enabled; }

  /**
   * Query the LLM with a solver state snapshot.
   * Returns suggestions for decisions and lemmas.
   */
  LLMResponse query(const SolverSnapshot& snapshot);

  /** Store the original formula (or summary) for prompts. */
  void setFormula(const std::string& formula);

  /** Set the formula file path for summarization. */
  void setFormulaFile(const std::string& path);

  /** Attach analysis and rejected-lemma feedback to be prepended to the next prompt. */
  void setLastFeedback(const std::string& analysis,
                       const std::vector<std::string>& rejectedLemmas,
                       const std::vector<std::string>& rejectionReasons);

  /** Reset per-instance feedback state. */
  void notifyNewInstance();

 private:
  // Offline tests exercise the real builder without invoking query()/HTTP.
  friend struct LLMClientPromptTestAccess;

  /** Feedback carried over between calls on the same instance. */
  std::string d_lastAnalysis;
  std::vector<std::string> d_lastRejectedLemmas;
  std::vector<std::string> d_lastRejectionReasons;

  /** Build the prompt from solver state. */
  std::string buildPrompt(const SolverSnapshot& snapshot) const;

  /** Summarize a large formula file. */
  std::string summarizeFormula(const std::string& path) const;

  /**
   * Extract assertions from the formula file that are relevant to
   * the given conflict variables. Returns declarations + related asserts.
   */
  std::string extractRelevantAssertions(
      const std::map<std::string, int>& conflictVarFreq) const;

  /** Send HTTP POST to DeepSeek API. */
  std::string httpPost(const std::string& jsonPayload) const;

  /** Parse LLM response JSON into structured result. */
  LLMResponse parseResponse(const std::string& rawResponse) const;

  /** Simple JSON string escaping. */
  static std::string jsonEscape(const std::string& s);

  /** Extract JSON value by key (simple parser). */
  static std::string extractJsonValue(const std::string& json,
                                      const std::string& key);

  /** Extract JSON array by key. */
  static std::string extractJsonArray(const std::string& json,
                                      const std::string& key);

  // Configuration
  std::string d_apiKey;
  std::string d_endpoint = "https://api.deepseek.com/v1/chat/completions";
  std::string d_model = "deepseek-chat";
  long d_timeoutMs = 60000;
  bool d_enabled = false;

  // Formula context
  std::string d_formula;           // static summary (declarations etc)
  std::string d_formulaFile;
  std::vector<std::string> d_formulaLines;  // cached file lines

  // Diagnostic history (fed back into subsequent prompts)
  std::deque<std::string> d_diagnosticHistory;
  static constexpr size_t MAX_DIAGNOSTIC_HISTORY = 5;

  // libcurl handle
  CURL* d_curl = nullptr;
};


}  // namespace z3llm

#endif  // CVC5__PROP__LLM_CLIENT_H
