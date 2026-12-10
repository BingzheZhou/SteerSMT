#include "vendor/json.hpp"
#include "llm_client.h"
#include "smtlib_status_filter.h"
#include "llm_connect_override.h"
#include "nontrivial_split_prompt.h"
/* LLM client implementation for the Z3 host. */

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <set>
#include <sstream>
#include <stdexcept>

namespace z3llm {


/* ======================================================================== */
/*  StuckDetector implementation                                            */
/* ======================================================================== */

StuckDetector::StuckDetector() {}

void StuckDetector::notifyConflict(const std::vector<int>& conflictVars)
{
  d_totalConflicts++;
  d_conflictsSinceLastLLM++;

  // Record timestamp for conflict rate tracking
  auto now = std::chrono::steady_clock::now();
  double ts = std::chrono::duration<double>(now.time_since_epoch()).count();
  d_conflictTimestamps.push_back(ts);
  if (d_conflictTimestamps.size() > WINDOW_SIZE)
  {
    d_conflictTimestamps.pop_front();
  }

  // Track conflict variable frequency
  for (int v : conflictVars)
  {
    d_conflictVarFreq[std::abs(v)]++;
    d_totalConflictLits++;
  }
}

void StuckDetector::notifyBacktrack(size_t fromLevel, size_t toLevel)
{
  if (fromLevel > toLevel)
  {
    double depth = static_cast<double>(fromLevel - toLevel);
    d_recentBacktrackDepths.push_back(depth);
    if (d_recentBacktrackDepths.size() > WINDOW_SIZE)
    {
      d_recentBacktrackDepths.pop_front();
    }
  }
}

void StuckDetector::notifyRestart() { d_totalRestarts++; }

void StuckDetector::notifyLearnedClause(int lbd)
{
  d_recentLBDs.push_back(lbd);
  if (d_recentLBDs.size() > WINDOW_SIZE)
  {
    d_recentLBDs.pop_front();
  }
  d_globalLBDSum += lbd;
  d_globalLBDCount++;
}

void StuckDetector::notifyPhaseFlip(int var)
{
  d_phaseFlipCount[std::abs(var)]++;
}

void StuckDetector::setTimeBudget(double seconds) { d_timeBudget = seconds; }

void StuckDetector::setElapsed(double seconds) { d_elapsed = seconds; }

double StuckDetector::getAvgLBD() const
{
  if (d_globalLBDCount == 0) return 0.0;
  return d_globalLBDSum / d_globalLBDCount;
}

double StuckDetector::getAvgBacktrackDepth() const
{
  if (d_recentBacktrackDepths.empty()) return 0.0;
  double sum = std::accumulate(
      d_recentBacktrackDepths.begin(), d_recentBacktrackDepths.end(), 0.0);
  return sum / d_recentBacktrackDepths.size();
}

bool StuckDetector::conflictRateStalling() const
{
  if (d_conflictTimestamps.size() < WINDOW_SIZE) return false;

  // Compare conflict rate in first half vs second half of window
  size_t mid = d_conflictTimestamps.size() / 2;
  double firstHalfDuration = d_conflictTimestamps[mid] - d_conflictTimestamps[0];
  double secondHalfDuration =
      d_conflictTimestamps.back() - d_conflictTimestamps[mid];

  if (firstHalfDuration <= 0 || secondHalfDuration <= 0) return false;

  double firstRate = mid / firstHalfDuration;
  double secondRate = (d_conflictTimestamps.size() - mid) / secondHalfDuration;

  // Rate dropped by more than 50%
  return secondRate < firstRate * 0.5;
}

bool StuckDetector::lbdDegrading() const
{
  if (d_recentLBDs.size() < WINDOW_SIZE / 2 || d_globalLBDCount < WINDOW_SIZE)
  {
    return false;
  }

  double globalAvg = d_globalLBDSum / d_globalLBDCount;
  double recentSum =
      std::accumulate(d_recentLBDs.begin(), d_recentLBDs.end(), 0.0);
  double recentAvg = recentSum / d_recentLBDs.size();

  // Recent LBD is 2x worse than global average
  return recentAvg > globalAvg * 2.0;
}

bool StuckDetector::conflictVarConcentrated() const
{
  if (d_totalConflictLits < 100 || d_conflictVarFreq.empty()) return false;

  // Find top-3 most frequent conflict variables
  std::vector<int> freqs;
  freqs.reserve(d_conflictVarFreq.size());
  for (const auto& p : d_conflictVarFreq)
  {
    freqs.push_back(p.second);
  }
  std::sort(freqs.rbegin(), freqs.rend());

  size_t topN = std::min<size_t>(3, freqs.size());
  int topSum = 0;
  for (size_t i = 0; i < topN; i++)
  {
    topSum += freqs[i];
  }

  // Top-3 variables account for >60% of all conflict appearances
  return static_cast<double>(topSum) / d_totalConflictLits > 0.6;
}

bool StuckDetector::shallowBacktracking() const
{
  if (d_recentBacktrackDepths.size() < WINDOW_SIZE / 2) return false;
  double avg = getAvgBacktrackDepth();
  // Average backtrack depth < 3 levels means shallow conflicts
  return avg < 3.0;
}

bool StuckDetector::highPhaseFlipRate() const
{
  if (d_phaseFlipCount.empty()) return false;

  int totalFlips = 0;
  int maxFlips = 0;
  for (const auto& p : d_phaseFlipCount)
  {
    totalFlips += p.second;
    maxFlips = std::max(maxFlips, p.second);
  }

  // Some variable has flipped more than 20 times
  return maxFlips > 20;
}

void StuckDetector::updateAssignmentCoverage(size_t assignedAtoms,
                                             size_t totalAtoms,
                                             size_t maxDecisionLevel)
{
  double ratio = totalAtoms > 0
      ? static_cast<double>(assignedAtoms) / totalAtoms
      : 0.0;
  d_progressHistory.push_back({d_totalConflicts, ratio, maxDecisionLevel});
  if (d_progressHistory.size() > PROGRESS_WINDOW)
  {
    d_progressHistory.pop_front();
  }
}

bool StuckDetector::progressStalled() const
{
  if (d_progressHistory.size() < PROGRESS_WINDOW) return false;

  const auto& oldest = d_progressHistory.front();
  const auto& newest = d_progressHistory.back();

  // Need a meaningful gap in conflicts between snapshots
  if (newest.conflicts - oldest.conflicts < 500) return false;

  // Coverage ratio hasn't grown (or shrunk)
  double coverageGrowth = newest.coverageRatio - oldest.coverageRatio;

  // Decision level hasn't increased
  bool levelStalled = (newest.maxDecisionLevel <= oldest.maxDecisionLevel);

  // Stalled if: coverage not growing AND level not deepening
  return coverageGrowth <= 0.01 && levelStalled;
}

double StuckDetector::getCurrentConflictRate() const
{
  if (d_conflictTimestamps.size() < 10) return 0.0;
  double duration =
      d_conflictTimestamps.back() - d_conflictTimestamps.front();
  if (duration <= 0) return 0.0;
  return d_conflictTimestamps.size() / duration;
}

bool StuckDetector::costBenefitPositive() const
{
  double conflictRate = getCurrentConflictRate();
  if (conflictRate <= 0) return true;  // can't estimate, default to yes

  // Cost: conflicts we'd miss during LLM call
  double costConflicts = conflictRate * d_avgLLMCallDuration;

  // Benefit: estimate from past LLM effectiveness
  // If no past data, assume moderate benefit
  double benefitConflicts;
  if (d_llmDecisionsTotal > 0 && d_avgLLMSurvival > 0)
  {
    // Past LLM decisions survived avgSurvival conflicts each.
    // A good decision that survives many conflicts means the solver
    // didn't need to explore those branches otherwise.
    // Rough estimate: benefit = survival * 2 (decisions prune subtrees)
    benefitConflicts = d_avgLLMSurvival * 2.0;
  }
  else
  {
    // First call: assume moderate benefit (2x cost as threshold)
    benefitConflicts = costConflicts * 2.0;
  }

  return benefitConflicts > costConflicts;
}

void StuckDetector::setAvgLLMCallDuration(double seconds)
{
  d_avgLLMCallDuration = seconds;
}

void StuckDetector::updateLLMEffectiveness(double avgSurvival)
{
  // Exponential moving average
  if (d_llmDecisionsTotal == 0)
  {
    d_avgLLMSurvival = avgSurvival;
  }
  else
  {
    d_avgLLMSurvival = 0.7 * d_avgLLMSurvival + 0.3 * avgSurvival;
  }
  d_llmDecisionsTotal++;
}

bool StuckDetector::isStuck() const
{
  // Guard: not enough data yet
  if (d_totalConflicts < d_minConflictsBeforeLLM) return false;

  // Guard: minimum interval between LLM calls
  if (d_conflictsSinceLastLLM < d_minIntervalConflicts) return false;

  // === PROGRESS CHECK (ablation: d_useProgressCheck) ===
  if (d_useProgressCheck)
  {
    bool stalled = progressStalled();
    if (!d_progressHistory.empty())
    {
      const auto& oldest = d_progressHistory.front();
      const auto& newest = d_progressHistory.back();
      std::cerr << "[cvc5upllm] DIAG progress_check:"
                << " stalled=" << (stalled ? "yes" : "no")
                << " coverage_old=" << oldest.coverageRatio
                << " coverage_new=" << newest.coverageRatio
                << " level_old=" << oldest.maxDecisionLevel
                << " level_new=" << newest.maxDecisionLevel
                << "\n";
    }
    if (!stalled) return false;
  }

  // === STATISTICAL TRIGGERS ===
  bool t_conc  = conflictVarConcentrated();
  bool t_lbd   = lbdDegrading();
  bool t_rate  = conflictRateStalling();
  bool t_rst   = (d_totalRestarts > 50);
  bool t_shallow = shallowBacktracking();
  int triggers = (int)t_conc + (int)t_lbd + (int)t_rate + (int)t_rst + (int)t_shallow;

  std::cerr << "[cvc5upllm] DIAG triggers=" << triggers
            << " (conc=" << t_conc
            << " lbd=" << t_lbd
            << " rate=" << t_rate
            << " restarts=" << t_rst
            << " shallow=" << t_shallow
            << ") conflicts=" << d_totalConflicts
            << " since_last=" << d_conflictsSinceLastLLM
            << "\n";

  if (triggers < 1) return false;

  // === COST-BENEFIT CHECK (ablation: d_useCostBenefit) ===
  if (d_useCostBenefit)
  {
    double conflictRate = getCurrentConflictRate();
    double cost = conflictRate * d_avgLLMCallDuration;
    double benefit = (d_llmDecisionsTotal > 0 && d_avgLLMSurvival > 0)
        ? d_avgLLMSurvival * 2.0
        : cost * 2.0;
    bool positive = benefit > cost;
    std::cerr << "[cvc5upllm] DIAG cost_benefit:"
              << " rate=" << conflictRate
              << " cost=" << cost
              << " benefit=" << benefit
              << " survival_ema=" << d_avgLLMSurvival
              << " => " << (positive ? "CALL" : "SKIP")
              << "\n";
    if (!positive) return false;
  }

  return true;
}

void StuckDetector::notifyLLMCalled()
{
  d_conflictsSinceLastLLM = 0;
  d_llmCallCount++;

  // Increase minimum interval with each call (diminishing returns)
  d_minIntervalConflicts =
      static_cast<size_t>(1000 * std::pow(1.5, d_llmCallCount));
}

/* ======================================================================== */
/*  LLMClient implementation                                                */
/* ======================================================================== */

// libcurl write callback
static size_t curlWriteCallback(char* ptr,
                                size_t size,
                                size_t nmemb,
                                void* userdata)
{
  std::string* response = static_cast<std::string*>(userdata);
  response->append(ptr, size * nmemb);
  return size * nmemb;
}

LLMClient::LLMClient()
{
  curl_global_init(CURL_GLOBAL_DEFAULT);
  d_curl = curl_easy_init();
}

LLMClient::~LLMClient()
{
  if (d_curl)
  {
    curl_easy_cleanup(d_curl);
  }
  curl_global_cleanup();
}

void LLMClient::setApiKey(const std::string& key) { d_apiKey = key; }

void LLMClient::setEndpoint(const std::string& endpoint)
{
  d_endpoint = endpoint;
}

void LLMClient::setTimeout(long timeoutMs) { d_timeoutMs = timeoutMs; }

void LLMClient::setEnabled(bool enabled) { d_enabled = enabled; }

void LLMClient::setFormula(const std::string& formula)
{
  d_formula = steersmt::strip_status_metadata(formula);
}

void LLMClient::setFormulaFile(const std::string& path)
{
  d_formulaFile = path;

  // Remove answer metadata before any line selection or prompt truncation.
  // The solver still reads the original file independently.
  d_formulaLines.clear();
  std::ifstream file(path);
  if (file.is_open())
  {
    const std::string content((std::istreambuf_iterator<char>(file)),
                              std::istreambuf_iterator<char>());
    std::istringstream sanitized(steersmt::strip_status_metadata(content));
    std::string line;
    while (std::getline(sanitized, line))
    {
      d_formulaLines.push_back(line);
    }
  }

  d_formula = summarizeFormula(path);
}

std::string LLMClient::summarizeFormula(const std::string& path) const
{
  std::ifstream file(path);
  if (!file.is_open()) return "[formula file not found]";
  const std::string content((std::istreambuf_iterator<char>(file)),
                            std::istreambuf_iterator<char>());
  std::istringstream sanitized(steersmt::strip_status_metadata(content));

  // Count total lines first
  std::string line;
  std::vector<std::string> lines;
  while (std::getline(sanitized, line))
  {
    lines.push_back(line);
  }

  size_t totalLines = lines.size();

  // Small formula: return everything
  if (totalLines <= 2000)
  {
    std::ostringstream oss;
    for (const auto& l : lines)
    {
      oss << l << "\n";
    }
    return oss.str();
  }

  // Large formula: extract key parts
  std::ostringstream summary;
  summary << "; [Formula summarized: " << totalLines
          << " lines total]\n\n";

  // 1. Extract set-logic, declare-fun, declare-const (first 500 lines max)
  summary << "; === Declarations ===\n";
  int declCount = 0;
  for (const auto& l : lines)
  {
    if (l.find("set-logic") != std::string::npos
        || l.find("declare-fun") != std::string::npos
        || l.find("declare-const") != std::string::npos
        || l.find("define-fun") != std::string::npos)
    {
      summary << l << "\n";
      declCount++;
      if (declCount > 200) {
        summary << "; ... (" << totalLines << " lines, truncated declarations)\n";
        break;
      }
    }
  }

  // 2. Extract first 20 and last 20 assertions for structure
  summary << "\n; === First assertions (structure sample) ===\n";
  int assertCount = 0;
  for (const auto& l : lines)
  {
    if (l.find("(assert") != std::string::npos)
    {
      summary << l << "\n";
      assertCount++;
      if (assertCount >= 20) break;
    }
  }

  // Last 20 assertions
  summary << "\n; === Last assertions ===\n";
  std::vector<std::string> lastAsserts;
  for (auto it = lines.rbegin(); it != lines.rend(); ++it)
  {
    if (it->find("(assert") != std::string::npos)
    {
      lastAsserts.push_back(*it);
      if (lastAsserts.size() >= 20) break;
    }
  }
  for (auto it = lastAsserts.rbegin(); it != lastAsserts.rend(); ++it)
  {
    summary << *it << "\n";
  }

  // 3. Extract check-sat and any exit
  summary << "\n; === Check ===\n";
  for (const auto& l : lines)
  {
    if (l.find("check-sat") != std::string::npos
        || l.find("(exit)") != std::string::npos)
    {
      summary << l << "\n";
    }
  }

  // 4. Statistics
  int totalAsserts = 0;
  int totalDecls = 0;
  for (const auto& l : lines)
  {
    if (l.find("(assert") != std::string::npos) totalAsserts++;
    if (l.find("declare-fun") != std::string::npos
        || l.find("declare-const") != std::string::npos)
      totalDecls++;
  }
  summary << "\n; === Statistics ===\n";
  summary << "; Total lines: " << totalLines << "\n";
  summary << "; Total declarations: " << totalDecls << "\n";
  summary << "; Total assertions: " << totalAsserts << "\n";

  return summary.str();
}

std::string LLMClient::extractRelevantAssertions(
    const std::map<std::string, int>& conflictVarFreq) const
{
  if (d_formulaLines.empty() || conflictVarFreq.empty()) return "";

  // 1. Extract variable names from conflict atoms
  //    e.g. "(>= (+ A_itev12 (* (- 1) A_itev13)) 0)" -> {"A_itev12", "A_itev13"}
  std::vector<std::string> hotVarNames;
  // Take top-10 conflict atoms, extract identifiers
  std::vector<std::pair<std::string, int>> sorted(
      conflictVarFreq.begin(), conflictVarFreq.end());
  std::sort(sorted.begin(), sorted.end(),
            [](const auto& a, const auto& b) { return a.second > b.second; });

  std::set<std::string> seenNames;
  for (size_t i = 0; i < std::min<size_t>(10, sorted.size()); i++)
  {
    const std::string& atom = sorted[i].first;
    // Simple tokenizer: extract words that look like variable names
    // (sequences of alphanumeric + underscore, not starting with digit)
    std::string token;
    for (size_t j = 0; j < atom.size(); j++)
    {
      char c = atom[j];
      if (std::isalnum(c) || c == '_')
      {
        token += c;
      }
      else
      {
        if (!token.empty() && !std::isdigit(token[0])
            && token != "or" && token != "and" && token != "not"
            && token != "ite" && token != "true" && token != "false"
            && token.size() > 1)
        {
          if (seenNames.insert(token).second)
          {
            hotVarNames.push_back(token);
          }
        }
        token.clear();
      }
    }
    if (!token.empty() && !std::isdigit(token[0])
        && token.size() > 1)
    {
      if (seenNames.insert(token).second)
      {
        hotVarNames.push_back(token);
      }
    }
  }

  if (hotVarNames.empty()) return "";

  // 2. Find assertions mentioning any of these variable names
  std::ostringstream result;
  result << "; === RELEVANT ASSERTIONS (mentioning conflict variables) ===\n";
  result << "; Conflict variables: ";
  for (size_t i = 0; i < std::min<size_t>(10, hotVarNames.size()); i++)
  {
    if (i > 0) result << ", ";
    result << hotVarNames[i];
  }
  result << "\n\n";

  int found = 0;
  for (const auto& line : d_formulaLines)
  {
    if (line.find("(assert") == std::string::npos) continue;

    // Check if this assertion mentions any hot variable
    for (const auto& varName : hotVarNames)
    {
      if (line.find(varName) != std::string::npos)
      {
        // Truncate very long assertions
        if (line.size() <= 500)
        {
          result << line << "\n";
        }
        else
        {
          result << line.substr(0, 500) << " ... [truncated]\n";
        }
        found++;
        break;  // don't add same line twice
      }
    }
    if (found >= 30) break;  // cap at 30 relevant assertions
  }

  result << "; (" << found << " relevant assertions found)\n";
  return result.str();
}

void LLMClient::setLastFeedback(
    const std::string& analysis,
    const std::vector<std::string>& rejectedLemmas,
    const std::vector<std::string>& rejectionReasons)
{
  d_lastAnalysis = analysis;
  d_lastRejectedLemmas = rejectedLemmas;
  d_lastRejectionReasons = rejectionReasons;
}

void LLMClient::notifyNewInstance()
{
  d_lastAnalysis.clear();
  d_lastRejectedLemmas.clear();
  d_lastRejectionReasons.clear();
}

namespace {
template <class T>
nlohmann::json nativeContextOptional(const std::optional<T>& value)
{
  return value ? nlohmann::json(*value) : nlohmann::json(nullptr);
}

// Extra request-local evidence, never a replacement or extension of the exact
// allowed-atom lists. This function is reached only for the explicit opt-in.
void appendNativeContext(std::ostringstream& prompt,
                         const SolverSnapshot& snapshot)
{
  namespace nc = ::steersmt::native_context;
  const auto& context = snapshot.nativeContext;
  nlohmann::json body;
  body["schema_version"] = "native_context_prompt_v25";
  body["backend"] = nc::name(context.backend);
  body["collection"] = context.requested ? "requested" : "not_collected";
  body["atom_metadata_available"] = context.requested
      ? nlohmann::json(context.atomMetadataAvailable) : nlohmann::json(nullptr);
  body["clause_context_available"] = context.requested
      ? nlohmann::json(context.clauseContextAvailable) : nlohmann::json(nullptr);
  body["allowed_atom_count"] = context.requested
      ? nlohmann::json(context.allowedAtomCount) : nlohmann::json(nullptr);
  body["LBD"] = nullptr;
  body["clause_recency"] = nullptr;
  body["exact_clause_origin"] = nullptr;
  body["scan"] = {
      {"clause_refs", context.requested
          ? nativeContextOptional(context.clauseRefsScanned) : nlohmann::json(nullptr)},
      {"literal_reads", context.requested
          ? nativeContextOptional(context.literalReads) : nlohmann::json(nullptr)},
      {"clause_text_bytes", context.requested
          ? nativeContextOptional(context.clauseTextBytes) : nlohmann::json(nullptr)},
      {"incomplete_clauses_skipped", context.requested
          ? nativeContextOptional(context.incompleteClausesSkipped) : nlohmann::json(nullptr)},
      {"oversize_clauses_skipped", context.requested
          ? nativeContextOptional(context.oversizeClausesSkipped) : nlohmann::json(nullptr)}};
  body["atoms"] = nullptr;
  if (context.requested && context.atomMetadataAvailable)
  {
    body["atoms"] = nlohmann::json::array();
    for (const auto& atom : context.atoms)
    {
      if (body["atoms"].size() >= nc::maxAtoms) break;
      const bool unassigned = atom.list == nc::AtomList::Unassigned;
      // Do not render an index that does not refer to an original input list.
      if (atom.index >= (unassigned ? snapshot.unassignedAtoms.size()
                                   : snapshot.currentAssignment.size())) continue;
      nlohmann::json row = {
          {"list", unassigned ? "UNASSIGNED" : "CURRENT_PARTIAL_ASSIGNMENT"},
          {"index_0_based", atom.index},
          {"native_variable", atom.nativeVariable >= 0
              ? nlohmann::json(atom.nativeVariable) : nlohmann::json(nullptr)},
          {"value", unassigned ? nlohmann::json(nullptr)
                                : nativeContextOptional(atom.value)},
          {"decision_level", unassigned ? nlohmann::json(nullptr)
                                         : nativeContextOptional(atom.decisionLevel)},
          {"user_scope", unassigned ? nlohmann::json(nullptr)
                                     : nativeContextOptional(atom.userScope)},
          {"introduction_user_scope", nativeContextOptional(atom.introScope)},
          {"reason", unassigned || atom.reasonKind == nc::ReasonKind::Unknown
              ? nlohmann::json(nullptr) : nlohmann::json(nc::name(atom.reasonKind))},
          {"activity", atom.activity && std::isfinite(*atom.activity)
              ? nlohmann::json(*atom.activity) : nlohmann::json(nullptr)}};
      body["atoms"].push_back(std::move(row));
    }
  }
  body["clauses"] = nullptr;
  if (context.requested && context.clauseContextAvailable)
  {
    body["clauses"] = nlohmann::json::array();
    std::size_t textBytes = 0;
    for (const auto& clause : context.clauses)
    {
      if (body["clauses"].size() >= nc::maxClauses) break;
      if (clause.smtlib.empty()
          || clause.smtlib.size() > nc::maxClauseTextBytes - textBytes) continue;
      textBytes += clause.smtlib.size();
      body["clauses"].push_back({
          {"clause", clause.smtlib},
          {"current_database_kind", nc::name(clause.databaseKind)},
          {"user_scope", clause.userScope},
          {"is_selected_atom_reason", clause.selectedAtomReason}});
    }
  }
  prompt << "\n=== NATIVE SEARCH CONTEXT (additional evidence only) ===\n"
         << "This is a bounded view of current native state, not recent conflict history.\n"
         << "null means unknown, unavailable or not applicable; it is not an observed zero.\n"
         << "Persistent/removable are current clause database categories, not clause origin or recency.\n"
         << "User/introduction scopes are native scope metadata, not time or original-formula provenance.\n"
         << "decision_or_unit does not distinguish a decision from a unit assignment; lazy theory reasons have not been materialized.\n"
         << "Atom metadata uses zero-based references to the ORIGINAL assignment/unassigned lists above; an unassigned atom has no current value, decision level or reason.\n"
         << "Clauses may mention context-only atoms. Such atoms are NOT permitted in returned cuts unless their exact text also appears in the existing allowed assignment/unassigned lists.\n"
         << "This block does not enlarge the allowed atom pool or change the output schema.\n"
         << body.dump() << "\n";
}
}  // namespace

namespace {
constexpr char kProofFirstPromptEnv[] = "CVC5_STEER_PROOF_FIRST_PROMPT";
constexpr char kInvalidProofFirstPrompt[] =
    "invalid CVC5_STEER_PROOF_FIRST_PROMPT: expected exactly 0 or 1";

auto proofFirstPromptSettings()
{
  return ::steersmt::nontrivial_prompt::parse(std::getenv(kProofFirstPromptEnv));
}
}  // namespace

std::string LLMClient::buildPrompt(const SolverSnapshot& snapshot) const
{
  const auto splitPrompt = ::steersmt::nontrivial_prompt::parse(
      std::getenv("CVC5_STEER_NONTRIVIAL_SPLIT_PROMPT"));
  if (!splitPrompt.valid)
    throw std::invalid_argument(::steersmt::nontrivial_prompt::invalidReason());
  const auto nativeContext = ::steersmt::native_context::parse(
      std::getenv("CVC5_STEER_NATIVE_CONTEXT"));
  if (!nativeContext.valid)
    throw std::invalid_argument(::steersmt::native_context::invalidReason());
  const auto proofFirst = proofFirstPromptSettings();
  if (!proofFirst.valid)
    throw std::invalid_argument(kInvalidProofFirstPrompt);
  std::ostringstream prompt;

  // System context
  prompt << "You are an SMT (Satisfiability Modulo Theories) solving expert.\n";
  prompt << "A solver has reached its scheduled intervention time and needs useful search splits.\n";
  prompt << "Analyze the state and give actionable suggestions.\n\n";

  // Feedback from any previous attempt on this instance.
  if (!d_lastAnalysis.empty() || !d_lastRejectedLemmas.empty())
  {
    prompt << "=== PREVIOUS ATTEMPT (this instance) ===\n";
    if (!d_lastAnalysis.empty())
    {
      prompt << "Prior analysis: " << d_lastAnalysis << "\n";
    }
    if (!d_lastRejectedLemmas.empty())
    {
      prompt << "The following lemmas from your prior response were NOT usable"
                " and should not be repeated:\n";
      const size_t maxShow = 6;
      for (size_t i = 0; i < d_lastRejectedLemmas.size() && i < maxShow; ++i)
      {
        prompt << "  - " << d_lastRejectedLemmas[i];
        if (i < d_lastRejectionReasons.size())
        {
          prompt << "  [" << d_lastRejectionReasons[i] << "]";
        }
        prompt << "\n";
      }
    }
    prompt << "Please provide DIFFERENT lemmas and analysis this time.\n\n";
  }

  // A. Formula: declarations + conflict-relevant assertions
  prompt << "=== FORMULA ===\n";
  prompt << "Logic: " << snapshot.logic << "\n";
  prompt << "Variables: " << snapshot.numVars
         << ", Stored native clause objects: ";
  if (snapshot.nativeCountersAvailable && snapshot.nativeClauseCountAvailable) prompt << snapshot.numClauses;
  else prompt << "unknown (not exposed by host interface)";
  prompt << ", Theory atoms in snapshot pool: " << snapshot.numTheoryAtoms << "\n";

  // A1. Declarations (set-logic, declare-fun, etc.)
  if (!d_formulaLines.empty())
  {
    prompt << "\n; --- Declarations ---\n";
    int declCount = 0;
    for (const auto& l : d_formulaLines)
    {
      if (l.find("set-logic") != std::string::npos)
      {
        prompt << l << "\n";
      }
      else if (l.find("declare-fun") != std::string::npos
               || l.find("declare-const") != std::string::npos)
      {
        prompt << l << "\n";
        declCount++;
        if (declCount >= 50)
        {
          prompt << "; ... (truncated, total declarations in file)\n";
          break;
        }
      }
    }
  }

  // Native transfer supplies parsed ASTs, never raw source metadata.
  std::string relevant;
  if (!snapshot.conflictVarFreq.empty())
    relevant = extractRelevantAssertions(snapshot.conflictVarFreq);
  if (!relevant.empty()) prompt << "\n" << relevant << "\n";
  else if (!d_formula.empty()) {
    prompt << d_formula.substr(0, 16000) << "\n";
    if (d_formula.size() > 16000) prompt << "... [truncated]\n";
  }

  // B. VSIDS top-K
  if (!snapshot.vsidsTopK.empty())
  {
    prompt << "\n=== VSIDS TOP VARIABLES (highest activity) ===\n";
    for (const auto& p : snapshot.vsidsTopK)
    {
      prompt << "  " << p.first << "  score=" << p.second << "\n";
    }
  }

  // Learned clauses top-K by LBD
  if (!snapshot.learnedClausesTopK.empty())
  {
    prompt << "\n=== BEST LEARNED CLAUSES (low LBD) ===\n";
    for (const auto& p : snapshot.learnedClausesTopK)
    {
      prompt << "  " << p.first << "  LBD=" << p.second << "\n";
    }
  }

  // C. Conflict info
  prompt << "\n=== CONFLICT ANALYSIS ===\n";
  if (snapshot.nativeCountersAvailable) {
    prompt << "Native context conflicts: " << snapshot.totalConflicts << "\n";
    prompt << "Native context restarts: ";
    if (snapshot.nativeRestartCountAvailable) prompt << snapshot.totalRestarts;
    else prompt << "unknown (not collected by host interface)";
    prompt << "\n";
    prompt << "Native context decisions: " << snapshot.totalDecisions << "\n";
  } else prompt << "Native conflict/restart/decision counters: unknown (not exposed by host interface)\n";
  prompt << "Native decision depth: ";
  if(snapshot.nativeDecisionDepth)prompt << *snapshot.nativeDecisionDepth;
  else prompt << "unknown (not exposed by host interface)";
  prompt << "\nEffective remaining query/stage budget: ";
  if(snapshot.effectiveRemainingSeconds)prompt << *snapshot.effectiveRemainingSeconds << "s";
  else prompt << "unknown";
  prompt << "\n";
  if(!snapshot.guidanceGateReason.empty())prompt << "Guidance trigger: " << snapshot.guidanceGateReason << "\n";
  if (snapshot.avgBacktrackDepth > 0)
    prompt << "Avg backtrack depth: " << snapshot.avgBacktrackDepth << "\n";
  else prompt << "Avg backtrack depth: unknown (not collected)\n";
  if (snapshot.avgLBD > 0) prompt << "Avg LBD: " << snapshot.avgLBD << "\n";
  else prompt << "Avg LBD: unknown (not collected)\n";
  prompt << "Elapsed: " << snapshot.elapsedSeconds << "s\n";

  if (!snapshot.conflictVarFreq.empty())
  {
    prompt << "\nMost frequent conflict variables:\n";
    // Sort by frequency, show top 10
    std::vector<std::pair<std::string, int>> sorted(
        snapshot.conflictVarFreq.begin(), snapshot.conflictVarFreq.end());
    std::sort(sorted.begin(),
              sorted.end(),
              [](const auto& a, const auto& b) { return a.second > b.second; });
    int shown = 0;
    for (const auto& p : sorted)
    {
      prompt << "  " << p.first << ": " << p.second << " times\n";
      if (++shown >= 10) break;
    }
  }

  if (!snapshot.recentConflicts.empty())
  {
    prompt << "\nRecent conflict clauses:\n";
    for (const auto& c : snapshot.recentConflicts)
    {
      prompt << "  " << c << "\n";
    }
  }

  // D. Current assignment
  if (!snapshot.currentAssignment.empty())
  {
    prompt << "\n=== CURRENT PARTIAL ASSIGNMENT ===\n";
    int shown = 0;
    for (const auto& p : snapshot.currentAssignment)
    {
      prompt << "  " << p.first << " = " << (p.second ? "TRUE" : "FALSE")
             << "\n";
      if (++shown >= 30) {
        prompt << "  ... (" << snapshot.currentAssignment.size()
               << " total assignments)\n";
        break;
      }
    }
  }

  // E. Diagnostic history (from previous LLM calls)
  if (!d_diagnosticHistory.empty())
  {
    prompt << "\n=== YOUR PREVIOUS ANALYSES ===\n";
    int idx = 1;
    for (const auto& diag : d_diagnosticHistory)
    {
      prompt << "[Call " << idx++ << "] " << diag << "\n";
    }
  }

  // Show unassigned atoms (candidates for decisions)
  if (!snapshot.unassignedAtoms.empty())
  {
    prompt << "\n=== UNASSIGNED THEORY ATOMS (available for split clauses) ===\n";
    int shown = 0;
    for (const auto& atom : snapshot.unassignedAtoms)
    {
      prompt << "  " << atom << "\n";
      if (++shown >= 50)
      {
        prompt << "  ... (" << snapshot.unassignedAtoms.size()
               << " total unassigned)\n";
        break;
      }
    }
  }

  if (nativeContext.enabled) appendNativeContext(prompt, snapshot);

  // Feedback on previous suggestions
  if (!snapshot.previousFeedback.empty())
  {
    prompt << "\n=== FEEDBACK ON YOUR PREVIOUS SUGGESTIONS ===\n";
    for (const auto& fb : snapshot.previousFeedback)
    {
      prompt << "  " << fb.atom << " = " << (fb.value ? "TRUE" : "FALSE")
             << " survived " << fb.survivalConflicts << " conflicts"
             << (fb.wasUseful ? " (USEFUL)" : " (quickly backtracked)")
             << "\n";
    }
    prompt << "Use this feedback to improve your suggestions. "
              "Avoid repeating quickly-backtracked decisions. "
              "Build on useful ones.\n";
  }

  // Lemmas the verifier rejected because F does not entail them. We feed
  // these back so the LLM can avoid the same unsound patterns.
  if (!snapshot.rejectedLemmas.empty())
  {
    if (splitPrompt.enabled)
    {
      prompt << "\n=== PREVIOUS CANDIDATE FEEDBACK ===\n"
                "This earlier feedback is context, not a requirement to prove F-entailment.\n"
                "A counterexample to entailment does not make a speculative split invalid.\n"
                "Propose useful nontrivial cuts under the current split instructions.\n";
    }
    else
    {
    prompt << "\n=== LEMMAS REJECTED BY VERIFICATION (do not repeat) ===\n";
    prompt << "An independent entailment check (F |= L?) ran on each lemma\n"
              "from your previous response. The following lemmas were NOT\n"
              "entailed by the original formula, meaning they would be unsound\n"
              "if added. Please propose alternative lemmas that ARE provably\n"
              "implied by the formula.\n";
    }
    int shown = 0;
    for (const auto& r : snapshot.rejectedLemmas)
    {
      prompt << "  - " << r.clause << "\n    reason: " << r.reason << "\n";
      if (!r.counterModel.empty())
      {
        prompt << "    counterexample: " << r.counterModel << "\n";
      }
      if (++shown >= 8)
      {
        prompt << "  ... (" << snapshot.rejectedLemmas.size()
               << " total rejected)\n";
        break;
      }
    }
  }

  prompt << "\n=== INSTRUCTIONS ===\n"
            "Return a JSON object with only analysis and lemmas. Keep analysis under 80 words.\n"
            "Suggest 0 to 3 useful Boolean split clauses. Each must contain 1 to 4 literals.\n"
            "Use only exact atoms shown in CURRENT PARTIAL ASSIGNMENT or UNASSIGNED lists.\n"
            "A literal is an atom or (not ATOM); a clause is a literal or (or LIT1 LIT2 ...).\n"
            "Do not introduce constants, new atoms, repeated atoms, or complementary literals.\n"
            "These are speculative splits: the solver explores both each clause and its negation.\n"
            "Prefer short clauses involving high-activity or recent-conflict atoms when available.\n"
            "Return valid JSON only, without markdown. Schema:\n"
            "{\"analysis\":\"brief explanation\",\"lemmas\":[{\"clause\":\"(or EXACT_ATOM (not EXACT_ATOM2))\",\"reason\":\"brief reason\"}]}\n";

  if (splitPrompt.enabled)
    prompt << ::steersmt::nontrivial_prompt::instructions();
  if (proofFirst.enabled)
  {
    prompt << "\n=== FIRST CANDIDATE FOR VERIFIED LEMMA TRANSFER ===\n"
              "For the first candidate, prefer a short clause over the exact allowed atoms whose negation may conflict with a small set of displayed formula assertions or native clauses. "
              "Choose a consequence that would constrain the unresolved search component. "
              "In reason, name the displayed relationship that may make the negated branch contradictory and explain how the clause would help. "
              "Treat the current partial assignment as a search hint. Use temporary choices only to identify useful atoms. "
              "If the displayed constraints support no useful consequence, put a useful speculative split first. "
              "The solver will verify both sides. Keep the existing JSON schema and candidate limits.\n";
  }

  return prompt.str();
}

std::string LLMClient::jsonEscape(const std::string& s)
{
  std::ostringstream o;
  for (char c : s)
  {
    switch (c)
    {
      case '"': o << "\\\""; break;
      case '\\': o << "\\\\"; break;
      case '\n': o << "\\n"; break;
      case '\r': o << "\\r"; break;
      case '\t': o << "\\t"; break;
      default:
        if (static_cast<unsigned char>(c) < 0x20)
        {
          o << "\\u" << std::hex << std::setfill('0') << std::setw(4)
            << static_cast<int>(c);
        }
        else
        {
          o << c;
        }
    }
  }
  return o.str();
}

std::string LLMClient::httpPost(const std::string& jsonPayload) const
{
  if (!d_curl)
  {
    return "{\"error\": \"curl not initialized\"}";
  }

  const auto connect=::steersmt::deepseekLoopbackOverride(
      std::getenv("CVC5_LLM_CONNECT_PORT"),d_endpoint);
  if(!connect.valid)return "{\"error\":\"invalid fixed DeepSeek loopback transport configuration\"}";
  std::string responseData;
  // Reset options before releasing any lists: no dangling slist pointers remain
  // on this reusable easy handle, including error/early-return paths.
  struct ScopedLists {
    curl_slist* headers=nullptr;
    curl_slist* connectTo=nullptr;
    ~ScopedLists(){curl_slist_free_all(headers);curl_slist_free_all(connectTo);}
    static bool append(curl_slist*& list,const char* value){
      auto* next=curl_slist_append(list,value);if(!next)return false;list=next;return true;
    }
  } lists;
  struct ResetOnExit {CURL* handle;~ResetOnExit(){curl_easy_reset(handle);}} reset{d_curl};
  curl_easy_reset(d_curl);
  curl_easy_setopt(d_curl, CURLOPT_URL, d_endpoint.c_str());
  // URL, Host header, SNI, and certificate checks remain the official endpoint.
  curl_easy_setopt(d_curl, CURLOPT_SSL_VERIFYPEER,1L);
  curl_easy_setopt(d_curl, CURLOPT_SSL_VERIFYHOST,2L);
  if(connect.configured){
    if(!ScopedLists::append(lists.connectTo,connect.entry.c_str())
       ||curl_easy_setopt(d_curl,CURLOPT_CONNECT_TO,lists.connectTo)!=CURLE_OK
       ||curl_easy_setopt(d_curl,CURLOPT_PROXY,"")!=CURLE_OK)
      return "{\"error\":\"fixed DeepSeek loopback setup failed\"}";
  }
  curl_easy_setopt(d_curl, CURLOPT_POST, 1L);
  curl_easy_setopt(d_curl, CURLOPT_POSTFIELDS, jsonPayload.c_str());
  curl_easy_setopt(d_curl, CURLOPT_POSTFIELDSIZE, jsonPayload.size());
  curl_easy_setopt(d_curl, CURLOPT_WRITEFUNCTION, curlWriteCallback);
  curl_easy_setopt(d_curl, CURLOPT_WRITEDATA, &responseData);
  curl_easy_setopt(d_curl, CURLOPT_TIMEOUT_MS, d_timeoutMs);
  curl_easy_setopt(d_curl, CURLOPT_CONNECTTIMEOUT, 5L);
  // Force HTTP/1.1 to avoid HTTP/2 framing errors under high concurrent load.
  curl_easy_setopt(d_curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);

  std::string authHeader = "Authorization: Bearer " + d_apiKey;
  if(!ScopedLists::append(lists.headers,"Content-Type: application/json")
     ||!ScopedLists::append(lists.headers,authHeader.c_str())
     ||curl_easy_setopt(d_curl,CURLOPT_HTTPHEADER,lists.headers)!=CURLE_OK)
    return "{\"error\":\"request header setup failed\"}";
  CURLcode res = curl_easy_perform(d_curl);

  if (res != CURLE_OK)
  {
    return std::string("{\"error\": \"") + curl_easy_strerror(res) + "\"}";
  }

  return responseData;
}

std::string LLMClient::extractJsonValue(const std::string& json,
                                        const std::string& key)
{
  std::string searchKey = "\"" + key + "\"";
  size_t pos = json.find(searchKey);
  if (pos == std::string::npos) return "";

  pos = json.find(':', pos + searchKey.size());
  if (pos == std::string::npos) return "";
  pos++;

  // Skip whitespace
  while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\n'
                                || json[pos] == '\r' || json[pos] == '\t'))
  {
    pos++;
  }

  if (pos >= json.size()) return "";

  // String value
  if (json[pos] == '"')
  {
    pos++;
    std::string result;
    bool escaped = false;
    while (pos < json.size())
    {
      if (escaped)
      {
        result += json[pos];
        escaped = false;
      }
      else if (json[pos] == '\\')
      {
        escaped = true;
      }
      else if (json[pos] == '"')
      {
        break;
      }
      else
      {
        result += json[pos];
      }
      pos++;
    }
    return result;
  }

  // Boolean or number
  size_t end = json.find_first_of(",}]\n", pos);
  if (end == std::string::npos) end = json.size();
  std::string val = json.substr(pos, end - pos);
  // Trim whitespace
  while (!val.empty() && (val.back() == ' ' || val.back() == '\n'))
  {
    val.pop_back();
  }
  return val;
}

std::string LLMClient::extractJsonArray(const std::string& json,
                                        const std::string& key)
{
  std::string searchKey = "\"" + key + "\"";
  size_t pos = json.find(searchKey);
  if (pos == std::string::npos) return "[]";

  pos = json.find('[', pos + searchKey.size());
  if (pos == std::string::npos) return "[]";

  // Find matching bracket
  int depth = 0;
  size_t start = pos;
  for (; pos < json.size(); pos++)
  {
    if (json[pos] == '[')
      depth++;
    else if (json[pos] == ']')
    {
      depth--;
      if (depth == 0)
      {
        return json.substr(start, pos - start + 1);
      }
    }
  }
  return "[]";
}

LLMResponse LLMClient::parseResponse(const std::string& rawResponse) const
{
  using Json = nlohmann::json;
  LLMResponse result;
  if (rawResponse.empty()) {
    result.apiError = true;
    result.errorReason = "empty response";
    return result;
  }
  const Json envelope = Json::parse(rawResponse, nullptr, false);
  if (envelope.is_discarded() || !envelope.is_object()) {
    result.errorReason = "invalid response JSON";
    return result;
  }
  auto string_field = [](const Json& object, const char* name) -> std::string {
    auto it = object.find(name);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
  };
  result.responseModel = string_field(envelope, "model");
  if (envelope.contains("error") && !envelope.contains("choices")) {
    result.apiError = true;
    result.errorReason = "API error";
    return result;
  }
  if (envelope.contains("usage") && envelope["usage"].is_object()) {
    const auto& usage = envelope["usage"];
    auto token_count = [](const Json& value, size_t& output) {
      if (!value.is_number_integer() || value.is_boolean()) return false;
      if (value.is_number_unsigned()) {
        const auto v = value.get<uint64_t>();
        if (v > std::numeric_limits<size_t>::max()) return false;
        output = static_cast<size_t>(v);
      } else {
        const auto v = value.get<int64_t>();
        if (v < 0 || static_cast<uint64_t>(v) > std::numeric_limits<size_t>::max()) return false;
        output = static_cast<size_t>(v);
      }
      return true;
    };
    if (usage.contains("prompt_tokens") && usage.contains("completion_tokens")) {
      size_t prompt = 0, completion = 0;
      result.usageKnown = token_count(usage["prompt_tokens"], prompt)
                       && token_count(usage["completion_tokens"], completion);
      if (result.usageKnown) {
        result.promptTokens = prompt;
        result.completionTokens = completion;
      }
    }
  }
  Json body = envelope;
  if (envelope.contains("choices")) {
    const auto& choices = envelope["choices"];
    if (!choices.is_array() || choices.empty() || !choices[0].is_object()
        || !choices[0].contains("message") || !choices[0]["message"].is_object()
        || !choices[0]["message"].contains("content")
        || !choices[0]["message"]["content"].is_string()) {
      result.errorReason = "missing textual chat content";
      return result;
    }
    std::string content = choices[0]["message"]["content"].get<std::string>();
    body = Json::parse(content, nullptr, false);
    // Preserve the former tolerance for a surrounding markdown/explanation;
    // the extracted object must itself pass the complete JSON parser.
    if (body.is_discarded()) {
      const auto begin = content.find('{'), end = content.rfind('}');
      if (begin != std::string::npos && end != std::string::npos && begin <= end)
        body = Json::parse(content.substr(begin, end - begin + 1), nullptr, false);
    }
  }
  if (body.is_discarded() || !body.is_object()) {
    result.errorReason = "invalid JSON content";
    return result;
  }
  result.analysis = string_field(body, "analysis");
  auto objects = [&](const char* name, const auto& consume) {
    auto it = body.find(name);
    if (it != body.end() && it->is_array())
      for (const auto& item : *it) if (item.is_object()) consume(item);
  };
  objects("lemmas", [&](const Json& item) {
    const auto clause = string_field(item, "clause");
    if (!clause.empty()) result.lemmas.push_back({clause, string_field(item, "reason")});
  });
  // Keep legacy channels type-safe for client compatibility. The native host
  // continues to consume only lemmas and its unchanged bounded-clause filter.
  objects("decisions", [&](const Json& item) {
    const auto atom = string_field(item, "atom");
    if (!atom.empty() && item.contains("value") && item["value"].is_boolean())
      result.decisions.push_back({atom, item["value"].get<bool>(), string_field(item, "reason")});
  });
  objects("phases", [&](const Json& item) {
    const auto atom = string_field(item, "atom");
    if (!atom.empty() && item.contains("phase") && item["phase"].is_boolean())
      result.phases.push_back({atom, item["phase"].get<bool>()});
  });
  if (body.contains("priority_vars") && body["priority_vars"].is_array())
    for (const auto& item : body["priority_vars"])
      if (item.is_string()) result.priorityVars.push_back(item.get<std::string>());
  if (body.contains("suggest_restart") && body["suggest_restart"].is_boolean())
    result.suggestRestart = body["suggest_restart"].get<bool>();
  result.valid = !result.analysis.empty() || !result.decisions.empty() || !result.lemmas.empty();
  return result;
}

// FNV-1a 64-bit hash, stable across runs.
static uint64_t fnv1a64_of(const std::string& s)
{
  uint64_t h = 0xcbf29ce484222325ULL;
  for (unsigned char c : s)
  {
    h ^= (uint64_t)c;
    h *= 0x100000001b3ULL;
  }
  return h;
}

// Helper-only request policy. Disabled mode deliberately does not inspect the
// dedicated effort/token settings and retains the former payload byte order.
namespace {
struct FlashThinkingSettings
{
  bool valid = true;
  bool enabled = false;
  const char* effort = "low";
  unsigned maxTokens = 4096;
  const char* invalidKey = nullptr;
};
FlashThinkingSettings flashThinkingSettings()
{
  FlashThinkingSettings out;
  const char* flag = std::getenv("CVC5_STEER_FLASH_THINKING");
  if (!flag || (flag[0] == '0' && flag[1] == '\0')) return out;
  if (!(flag[0] == '1' && flag[1] == '\0'))
  {
    out.valid = false; out.invalidKey = "enable"; return out;
  }
  out.enabled = true;
  const char* effort = std::getenv("CVC5_STEER_FLASH_REASONING_EFFORT");
  if (effort)
  {
    if (!std::strcmp(effort, "low")) out.effort = "low";
    else if (!std::strcmp(effort, "high")) out.effort = "high";
    else if (!std::strcmp(effort, "max")) out.effort = "max";
    else { out.valid = false; out.invalidKey = "effort"; return out; }
  }
  const char* tokens = std::getenv("CVC5_STEER_FLASH_THINKING_MAX_TOKENS");
  if (tokens)
  {
    unsigned value = 0;
    if (!*tokens) { out.valid = false; out.invalidKey = "max_tokens"; return out; }
    for (const char* p = tokens; *p; ++p)
    {
      if (*p < '0' || *p > '9' || value > (8192u - unsigned(*p - '0')) / 10u)
      { out.valid = false; out.invalidKey = "max_tokens"; return out; }
      value = value * 10u + unsigned(*p - '0');
    }
    if (value == 0) { out.valid = false; out.invalidKey = "max_tokens"; return out; }
    out.maxTokens = value;
  }
  return out;
}
}  // namespace

LLMResponse LLMClient::query(const SolverSnapshot& snapshot)
{
  LLMResponse result;
  result.valid = false;

  if (!d_enabled || d_apiKey.empty())
  {
    return result;
  }

  const auto nativeContext = ::steersmt::native_context::parse(
      std::getenv("CVC5_STEER_NATIVE_CONTEXT"));
  if (!nativeContext.valid)
  {
    result.apiError = true;
    result.errorReason = ::steersmt::native_context::invalidReason();
    std::cerr << "[steersmt-native-context-prompt] {\"schema_version\":\"native_context_prompt_v25\",\"helper_only\":true,\"valid\":false,\"configuration_status\":\"INVALID_ENVIRONMENT\",\"HTTP_attempted\":false}\n";
    return result;
  }
  if (nativeContext.enabled)
    std::cerr << "[steersmt-native-context-prompt] {\"schema_version\":\"native_context_prompt_v25\",\"helper_only\":true,\"valid\":true,\"flag\":1,\"prompt_version\":\"bounded_actual_native_context_v1\",\"scope\":\"postgate_client_prompt_only\"}\n";

  const auto splitPrompt = ::steersmt::nontrivial_prompt::parse(
      std::getenv("CVC5_STEER_NONTRIVIAL_SPLIT_PROMPT"));
  if (!splitPrompt.valid)
  {
    result.apiError = true;
    result.errorReason = ::steersmt::nontrivial_prompt::invalidReason();
    std::cerr << "[steersmt-prompt] {\"schema_version\":\"nontrivial_split_prompt_v24\",\"helper_only\":true,\"valid\":false,\"configuration_status\":\"INVALID_ENVIRONMENT\",\"HTTP_attempted\":false}\n";
    return result;
  }
  if (splitPrompt.enabled)
    std::cerr << "[steersmt-prompt] {\"schema_version\":\"nontrivial_split_prompt_v24\",\"helper_only\":true,\"valid\":true,\"flag\":1,\"prompt_version\":\"nontrivial_background_theory_cuts_v1\",\"scope\":\"postgate_client_prompt_only\"}\n";

  const auto proofFirst = proofFirstPromptSettings();
  if (!proofFirst.valid)
  {
    result.apiError = true;
    result.errorReason = kInvalidProofFirstPrompt;
    std::cerr << "[steersmt-proof-first-prompt] {\"valid\":false,\"HTTP_attempted\":false}\n";
    return result;
  }
  if (proofFirst.enabled)
  {
    std::cerr << "[steersmt-proof-first-prompt] {\"valid\":true,\"flag\":1,\"scope\":\"postgate_client_prompt_only\"}\n";
  }

  auto thinking = flashThinkingSettings();
  if (thinking.enabled && d_model != "deepseek-flash")
  { thinking.valid = false; thinking.invalidKey = "model"; }
  if (!thinking.valid)
  {
    result.apiError = true;
    result.errorReason = std::string("invalid Flash thinking configuration: ") + thinking.invalidKey;
    std::cerr << "[steersmt-flash-thinking] {\"schema_version\":\"flash_thinking_client_settings_v1\",\"helper_only\":true,\"valid\":false,\"invalid_key\":\""
              << thinking.invalidKey << "\",\"HTTP_attempted\":false}\n";
    return result;
  }
  if (thinking.enabled)
    std::cerr << "[steersmt-flash-thinking] {\"schema_version\":\"flash_thinking_client_settings_v1\",\"helper_only\":true,\"valid\":true,\"flag\":1,\"thinking\":\"enabled\",\"reasoning_effort\":\""
              << thinking.effort << "\",\"max_tokens\":" << thinking.maxTokens
              << ",\"temperature_sent\":false,\"http_timeout_ms\":" << d_timeoutMs
              << ",\"response_channel\":\"message.content_only\",\"HTTP_attempted_by_this_event\":false}\n";

  // Build prompt
  std::string prompt = buildPrompt(snapshot);

  // Build API request JSON
  std::ostringstream request;
  request << "{"
          << "\"model\": \"" << d_model << "\","
          << "\"messages\": ["
          << "  {\"role\": \"system\", \"content\": \"You are an expert SMT "
             "solver assistant. Always respond with valid JSON only, no "
             "markdown.\"},"
          << "  {\"role\": \"user\", \"content\": \"" << jsonEscape(prompt)
          << "\"}"
          << "],";
  if (thinking.enabled)
  {
    request << "\"max_tokens\": " << thinking.maxTokens
            << ",\"thinking\":{\"type\":\"enabled\"}"
            << ",\"reasoning_effort\":\"" << thinking.effort << "\"";
  }
  else
  {
    request << "\"temperature\": 0,"
            << "\"max_tokens\": "
            << (std::getenv("CVC5_LLM_MAX_TOKENS")
                  ? std::atoi(std::getenv("CVC5_LLM_MAX_TOKENS"))
                  : 2048);
    request << ",\"thinking\":{\"type\":\"disabled\"}";
  }
  request << ",\"response_format\":{\"type\":\"json_object\"}";
  request << "}";

  // Debug: show prompt
  std::cerr << "\n======== [cvc5upllm] STEP 1: PROMPT SENT TO LLM ========\n"
            << prompt << "\n"
            << "======== END PROMPT (" << prompt.size() << " chars) ========\n"
            << std::endl;

  // Send request
  std::string rawResponse = httpPost(request.str());

  // Debug: show full raw response
  std::cerr << "\n======== [cvc5upllm] STEP 2: RAW API RESPONSE ========\n"
            << rawResponse << "\n"
            << "======== END RESPONSE (" << rawResponse.size()
            << " bytes) ========\n"
            << std::endl;

  // Parse response
  result = parseResponse(rawResponse);

  // Debug: show parsed results
  std::cerr << "\n======== [cvc5upllm] STEP 3: PARSED RESULTS ========\n";
  std::cerr << "Valid: " << (result.valid ? "YES" : "NO") << "\n";
  if (!result.analysis.empty())
  {
    std::cerr << "Analysis: " << result.analysis << "\n";
  }
  std::cerr << "Decisions (" << result.decisions.size() << "):\n";
  for (size_t i = 0; i < result.decisions.size(); i++)
  {
    std::cerr << "  [" << i << "] atom=\"" << result.decisions[i].atom
              << "\" value=" << (result.decisions[i].value ? "TRUE" : "FALSE")
              << " reason=\"" << result.decisions[i].reason << "\"\n";
  }
  std::cerr << "Lemmas (" << result.lemmas.size() << "):\n";
  for (size_t i = 0; i < result.lemmas.size(); i++)
  {
    std::cerr << "  [" << i << "] clause=\"" << result.lemmas[i].clause
              << "\" reason=\"" << result.lemmas[i].reason << "\"\n";
  }
  std::cerr << "======== END PARSED ========\n" << std::endl;

  // Store diagnostic for next call
  if (!result.analysis.empty())
  {
    d_diagnosticHistory.push_back(result.analysis);
    if (d_diagnosticHistory.size() > MAX_DIAGNOSTIC_HISTORY)
    {
      d_diagnosticHistory.pop_front();
    }
  }

  return result;
}


}  // namespace z3llm
