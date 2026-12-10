/******************************************************************************
 * This file is part of the cvc5 project.
 *
 * Copyright (c) 2009-2026 by the authors listed in the file AUTHORS
 * in the top-level source directory and their institutional affiliations.
 * All rights reserved.  See the file COPYING in the top-level source
 * directory for licensing information.
 * ****************************************************************************
 *
 * Contains code for handling command-line options.
 *
 * For each <module>_options.toml configuration file, mkoptions.py
 * expands this template and generates a <module>_options.h file.
 */

#include "cvc5_private.h"

// clang-format off
#ifndef CVC5__OPTIONS__ARITH_H
#define CVC5__OPTIONS__ARITH_H

#include "options/options.h"



namespace cvc5::internal::options {

namespace arith::longName {
  static constexpr const char* maxApproxDepth = "approx-branch-depth";
    static constexpr const char* brabTest = "arith-brab";
    static constexpr const char* arithEqSolver = "arith-eq-solver";
    static constexpr const char* arithExp = "arith-exp";
    static constexpr const char* arithPropagationMode = "arith-prop";
    static constexpr const char* arithPropAsLemmaLength = "arith-prop-clauses";
    static constexpr const char* arithRewriteEq = "arith-rewrite-equalities";
    static constexpr const char* arithStaticLearning = "arith-static-learning";
    static constexpr const char* collectPivots = "collect-pivot-stats";
    static constexpr const char* doCutAllBounded = "cut-all-bounded";
    static constexpr const char* exportDioDecompositions = "dio-decomps";
    static constexpr const char* arithDioSolver = "dio-solver";
    static constexpr const char* dioSolverTurns = "dio-turns";
    static constexpr const char* arithErrorSelectionRule = "error-selection-rule";
    static constexpr const char* havePenalties = "fc-penalties";
    static constexpr const char* arithHeuristicPivots = "heuristic-pivots";
    static constexpr const char* replayFailureLemma = "lemmas-on-replay-failure";
    static constexpr const char* maxCutsInContext = "maxCutsInContext";
    static constexpr const char* arithMLTrick = "miplib-trick";
    static constexpr const char* arithMLTrickSubstitutions = "miplib-trick-subs";
    static constexpr const char* newProp = "new-prop";
    static constexpr const char* nlCov = "nl-cov";
    static constexpr const char* nlCovForce = "nl-cov-force";
    static constexpr const char* nlCovLifting = "nl-cov-lift";
    static constexpr const char* nlCovLinearModel = "nl-cov-linear-model";
    static constexpr const char* nlCovProjection = "nl-cov-proj";
    static constexpr const char* nlCovPrune = "nl-cov-prune";
    static constexpr const char* nlCovVarElim = "nl-cov-var-elim";
    static constexpr const char* nlExt = "nl-ext";
    static constexpr const char* nlExtEntailConflicts = "nl-ext-ent-conf";
    static constexpr const char* nlExtFactor = "nl-ext-factor";
    static constexpr const char* nlExtFlattenMon = "nl-ext-flatten-mon";
    static constexpr const char* nlExtIncPrecision = "nl-ext-inc-prec";
    static constexpr const char* nlExtPurify = "nl-ext-purify";
    static constexpr const char* nlExtResBound = "nl-ext-rbound";
    static constexpr const char* nlExtRewrites = "nl-ext-rewrite";
    static constexpr const char* nlExtSplitZero = "nl-ext-split-zero";
    static constexpr const char* nlExtTfTaylorDegree = "nl-ext-tf-taylor-deg";
    static constexpr const char* nlExtTfTangentPlanes = "nl-ext-tf-tplanes";
    static constexpr const char* nlExtTangentPlanes = "nl-ext-tplanes";
    static constexpr const char* nlExtTangentPlanesInterleave = "nl-ext-tplanes-interleave";
    static constexpr const char* nlICP = "nl-icp";
    static constexpr const char* nlRlvMode = "nl-rlv";
    static constexpr const char* nlRlvAssertBounds = "nl-rlv-assert-bounds";
    static constexpr const char* pbRewrites = "pb-rewrites";
    static constexpr const char* arithPivotThreshold = "pivot-threshold";
    static constexpr const char* ppAssertMaxSubSize = "pp-assert-max-sub-size";
    static constexpr const char* arithPropagateMaxLength = "prop-row-length";
    static constexpr const char* replayEarlyCloseDepths = "replay-early-close-depth";
    static constexpr const char* lemmaRejectCutSize = "replay-lemma-reject-cut";
    static constexpr const char* replayNumericFailurePenalty = "replay-num-err-penalty";
    static constexpr const char* replayRejectCutSize = "replay-reject-cut";
    static constexpr const char* restrictedPivots = "restrict-pivots";
    static constexpr const char* revertArithModels = "revert-arith-models-on-unsat";
    static constexpr const char* rrTurns = "rr-turns";
    static constexpr const char* trySolveIntStandardEffort = "se-solve-int";
    static constexpr const char* arithSimplexCheckPeriod = "simplex-check-period";
    static constexpr const char* soiQuickExplain = "soi-qe";
    static constexpr const char* arithStandardCheckVarOrderPivots = "standard-effort-variable-order-pivots";
    static constexpr const char* arithUnateLemmaMode = "unate-lemmas";
    static constexpr const char* useApprox = "use-approx";
    static constexpr const char* useFC = "use-fcsimplex";
    static constexpr const char* useSOI = "use-soi";
}

enum class ArithPropagationMode
{
  NO_PROP, UNATE_PROP, BOUND_INFERENCE_PROP, BOTH_PROP,
  __MAX_VALUE = BOTH_PROP
};
std::ostream& operator<<(std::ostream& os, ArithPropagationMode mode);
ArithPropagationMode stringToArithPropagationMode(const std::string& optarg);

enum class ErrorSelectionRule
{
  MINIMUM_AMOUNT, VAR_ORDER, MAXIMUM_AMOUNT, SUM_METRIC,
  __MAX_VALUE = SUM_METRIC
};
std::ostream& operator<<(std::ostream& os, ErrorSelectionRule mode);
ErrorSelectionRule stringToErrorSelectionRule(const std::string& optarg);

enum class nlCovLiftingMode
{
  REGULAR, LAZARD,
  __MAX_VALUE = LAZARD
};
std::ostream& operator<<(std::ostream& os, nlCovLiftingMode mode);
nlCovLiftingMode stringTonlCovLiftingMode(const std::string& optarg);

enum class nlCovLinearModelMode
{
  NONE, INITIAL, PERSISTENT,
  __MAX_VALUE = PERSISTENT
};
std::ostream& operator<<(std::ostream& os, nlCovLinearModelMode mode);
nlCovLinearModelMode stringTonlCovLinearModelMode(const std::string& optarg);

enum class nlCovProjectionMode
{
  MCCALLUM, LAZARD, LAZARDMOD,
  __MAX_VALUE = LAZARDMOD
};
std::ostream& operator<<(std::ostream& os, nlCovProjectionMode mode);
nlCovProjectionMode stringTonlCovProjectionMode(const std::string& optarg);

enum class NlExtMode
{
  NONE, LIGHT, FULL,
  __MAX_VALUE = FULL
};
std::ostream& operator<<(std::ostream& os, NlExtMode mode);
NlExtMode stringToNlExtMode(const std::string& optarg);

enum class NlRlvMode
{
  NONE, INTERLEAVE, ALWAYS,
  __MAX_VALUE = ALWAYS
};
std::ostream& operator<<(std::ostream& os, NlRlvMode mode);
NlRlvMode stringToNlRlvMode(const std::string& optarg);

enum class ArithUnateLemmaMode
{
  ALL, EQUALITY, INEQUALITY, NO,
  __MAX_VALUE = NO
};
std::ostream& operator<<(std::ostream& os, ArithUnateLemmaMode mode);
ArithUnateLemmaMode stringToArithUnateLemmaMode(const std::string& optarg);

  // clang-format on

#if defined(CVC5_MUZZLED) || defined(CVC5_COMPETITION_MODE)
#define DO_SEMANTIC_CHECKS_BY_DEFAULT false
#else /* CVC5_MUZZLED || CVC5_COMPETITION_MODE */
#define DO_SEMANTIC_CHECKS_BY_DEFAULT true
#endif /* CVC5_MUZZLED || CVC5_COMPETITION_MODE */

      // clang-format off
struct HolderARITH
{
  int64_t maxApproxDepth = 200;
  uint64_t arithPropAsLemmaLength = 8;
  int64_t dioSolverTurns = 10;
  int64_t arithHeuristicPivots = 0;
  uint64_t maxCutsInContext = 65535;
  uint64_t arithMLTrickSubstitutions = 1;
  int64_t nlExtTfTaylorDegree = 4;
  uint64_t arithPivotThreshold = 2;
  uint64_t ppAssertMaxSubSize = 2;
  uint64_t arithPropagateMaxLength = 16;
  int64_t replayEarlyCloseDepths = 1;
  uint64_t lemmaRejectCutSize = 25500;
  int64_t replayNumericFailurePenalty = 4194304;
  uint64_t replayRejectCutSize = 25500;
  int64_t rrTurns = 3;
  uint64_t arithSimplexCheckPeriod = 200;
  int64_t arithStandardCheckVarOrderPivots = -1;
  ArithPropagationMode arithPropagationMode = ArithPropagationMode::BOTH_PROP;
  ErrorSelectionRule arithErrorSelectionRule = ErrorSelectionRule::MINIMUM_AMOUNT;
  nlCovLiftingMode nlCovLifting = nlCovLiftingMode::REGULAR;
  nlCovLinearModelMode nlCovLinearModel = nlCovLinearModelMode::NONE;
  nlCovProjectionMode nlCovProjection = nlCovProjectionMode::MCCALLUM;
  NlExtMode nlExt = NlExtMode::FULL;
  NlRlvMode nlRlvMode = NlRlvMode::NONE;
  ArithUnateLemmaMode arithUnateLemmaMode = ArithUnateLemmaMode::ALL;
  bool maxApproxDepthWasSetByUser = false;
  bool brabTest = true;
  bool brabTestWasSetByUser = false;
  bool arithEqSolver = false;
  bool arithEqSolverWasSetByUser = false;
  bool arithExp = true;
  bool arithExpWasSetByUser = false;
  bool arithPropagationModeWasSetByUser = false;
  bool arithPropAsLemmaLengthWasSetByUser = false;
  bool arithRewriteEq = false;
  bool arithRewriteEqWasSetByUser = false;
  bool arithStaticLearning = true;
  bool arithStaticLearningWasSetByUser = false;
  bool collectPivots = false;
  bool collectPivotsWasSetByUser = false;
  bool doCutAllBounded = false;
  bool doCutAllBoundedWasSetByUser = false;
  bool exportDioDecompositions = false;
  bool exportDioDecompositionsWasSetByUser = false;
  bool arithDioSolver = true;
  bool arithDioSolverWasSetByUser = false;
  bool dioSolverTurnsWasSetByUser = false;
  bool arithErrorSelectionRuleWasSetByUser = false;
  bool havePenalties = false;
  bool havePenaltiesWasSetByUser = false;
  bool arithHeuristicPivotsWasSetByUser = false;
  bool replayFailureLemma = false;
  bool replayFailureLemmaWasSetByUser = false;
  bool maxCutsInContextWasSetByUser = false;
  bool arithMLTrick = false;
  bool arithMLTrickWasSetByUser = false;
  bool arithMLTrickSubstitutionsWasSetByUser = false;
  bool newProp = true;
  bool newPropWasSetByUser = false;
  bool nlCov = true;
  bool nlCovWasSetByUser = false;
  bool nlCovForce = false;
  bool nlCovForceWasSetByUser = false;
  bool nlCovLiftingWasSetByUser = false;
  bool nlCovLinearModelWasSetByUser = false;
  bool nlCovProjectionWasSetByUser = false;
  bool nlCovPrune = false;
  bool nlCovPruneWasSetByUser = false;
  bool nlCovVarElim = true;
  bool nlCovVarElimWasSetByUser = false;
  bool nlExtWasSetByUser = false;
  bool nlExtEntailConflicts = false;
  bool nlExtEntailConflictsWasSetByUser = false;
  bool nlExtFactor = true;
  bool nlExtFactorWasSetByUser = false;
  bool nlExtFlattenMon = true;
  bool nlExtFlattenMonWasSetByUser = false;
  bool nlExtIncPrecision = true;
  bool nlExtIncPrecisionWasSetByUser = false;
  bool nlExtPurify = false;
  bool nlExtPurifyWasSetByUser = false;
  bool nlExtResBound = false;
  bool nlExtResBoundWasSetByUser = false;
  bool nlExtRewrites = true;
  bool nlExtRewritesWasSetByUser = false;
  bool nlExtSplitZero = false;
  bool nlExtSplitZeroWasSetByUser = false;
  bool nlExtTfTaylorDegreeWasSetByUser = false;
  bool nlExtTfTangentPlanes = true;
  bool nlExtTfTangentPlanesWasSetByUser = false;
  bool nlExtTangentPlanes = true;
  bool nlExtTangentPlanesWasSetByUser = false;
  bool nlExtTangentPlanesInterleave = false;
  bool nlExtTangentPlanesInterleaveWasSetByUser = false;
  bool nlICP = false;
  bool nlICPWasSetByUser = false;
  bool nlRlvModeWasSetByUser = false;
  bool nlRlvAssertBounds = false;
  bool nlRlvAssertBoundsWasSetByUser = false;
  bool pbRewrites = false;
  bool pbRewritesWasSetByUser = false;
  bool arithPivotThresholdWasSetByUser = false;
  bool ppAssertMaxSubSizeWasSetByUser = false;
  bool arithPropagateMaxLengthWasSetByUser = false;
  bool replayEarlyCloseDepthsWasSetByUser = false;
  bool lemmaRejectCutSizeWasSetByUser = false;
  bool replayNumericFailurePenaltyWasSetByUser = false;
  bool replayRejectCutSizeWasSetByUser = false;
  bool restrictedPivots = true;
  bool restrictedPivotsWasSetByUser = false;
  bool revertArithModels = false;
  bool revertArithModelsWasSetByUser = false;
  bool rrTurnsWasSetByUser = false;
  bool trySolveIntStandardEffort = false;
  bool trySolveIntStandardEffortWasSetByUser = false;
  bool arithSimplexCheckPeriodWasSetByUser = false;
  bool soiQuickExplain = false;
  bool soiQuickExplainWasSetByUser = false;
  bool arithStandardCheckVarOrderPivotsWasSetByUser = false;
  bool arithUnateLemmaModeWasSetByUser = false;
  bool useApprox = false;
  bool useApproxWasSetByUser = false;
  bool useFC = false;
  bool useFCWasSetByUser = false;
  bool useSOI = false;
  bool useSOIWasSetByUser = false;
};
  // clang-format on

#undef DO_SEMANTIC_CHECKS_BY_DEFAULT

}  // namespace cvc5::internal::options

#endif /* CVC5__OPTIONS__ARITH_H */
