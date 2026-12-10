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
#ifndef CVC5__OPTIONS__SMT_H
#define CVC5__OPTIONS__SMT_H

#include "options/options.h"



namespace cvc5::internal::options {

namespace smt::longName {
  static constexpr const char* abstractValues = "abstract-values";
    static constexpr const char* ackermann = "ackermann";
    static constexpr const char* bvToIntUsePow2 = "bv-to-int-use-pow2";
    static constexpr const char* BVAndIntegerGranularity = "bvand-integer-granularity";
    static constexpr const char* checkAbducts = "check-abducts";
    static constexpr const char* checkInterpolants = "check-interpolants";
    static constexpr const char* checkModelSubsolver = "check-model-subsolver";
    static constexpr const char* checkModels = "check-models";
    static constexpr const char* checkProofs = "check-proofs";
    static constexpr const char* checkSynthSol = "check-synth-sol";
    static constexpr const char* checkUnsatCores = "check-unsat-cores";
    static constexpr const char* debugCheckModels = "debug-check-models";
    static constexpr const char* deepRestartMode = "deep-restart";
    static constexpr const char* deepRestartFactor = "deep-restart-factor";
    static constexpr const char* difficultyMode = "difficulty-mode";
    static constexpr const char* earlyIteRemoval = "early-ite-removal";
    static constexpr const char* extRewPrep = "ext-rew-prep";
    static constexpr const char* foreignTheoryRewrite = "foreign-theory-rewrite";
    static constexpr const char* iandMode = "iand-mode";
    static constexpr const char* interpolantsMode = "interpolants-mode";
    static constexpr const char* doITESimp = "ite-simp";
    static constexpr const char* learnedRewrite = "learned-rewrite";
    static constexpr const char* minimalUnsatCores = "minimal-unsat-cores";
    static constexpr const char* modelCoresMode = "model-cores";
    static constexpr const char* modelVarElimUneval = "model-var-elim-uneval";
    static constexpr const char* doITESimpOnRepeat = "on-repeat-ite-simp";
    static constexpr const char* printDefs = "output-print-defs";
    static constexpr const char* printCoresFull = "print-cores-full";
    static constexpr const char* produceAbducts = "produce-abducts";
    static constexpr const char* produceAssertions = "produce-assertions";
    static constexpr const char* produceAssignments = "produce-assignments";
    static constexpr const char* produceDifficulty = "produce-difficulty";
    static constexpr const char* produceInterpolants = "produce-interpolants";
    static constexpr const char* produceLearnedLiterals = "produce-learned-literals";
    static constexpr const char* produceModels = "produce-models";
    static constexpr const char* produceProofs = "produce-proofs";
    static constexpr const char* unsatAssumptions = "produce-unsat-assumptions";
    static constexpr const char* produceUnsatCores = "produce-unsat-cores";
    static constexpr const char* proofMode = "proof-mode";
    static constexpr const char* repeatSimp = "repeat-simp";
    static constexpr const char* compressItes = "simp-ite-compress";
    static constexpr const char* simplifyWithCareEnabled = "simp-with-care";
    static constexpr const char* simplificationMode = "simplification";
    static constexpr const char* simplificationBoolConstProp = "simplification-bcp";
    static constexpr const char* solveBVAsInt = "solve-bv-as-int";
    static constexpr const char* solveIntAsBV = "solve-int-as-bv";
    static constexpr const char* solveRealAsInt = "solve-real-as-int";
    static constexpr const char* sortInference = "sort-inference";
    static constexpr const char* staticLearning = "static-learning";
    static constexpr const char* toCoreTimeout = "timeout-core-timeout";
    static constexpr const char* unconstrainedSimp = "unconstrained-simp";
    static constexpr const char* unsatCoresMode = "unsat-cores-mode";
}

enum class DeepRestartMode
{
  NONE, INPUT, INPUT_AND_SOLVABLE, INPUT_AND_PROP, ALL,
  __MAX_VALUE = ALL
};
std::ostream& operator<<(std::ostream& os, DeepRestartMode mode);
DeepRestartMode stringToDeepRestartMode(const std::string& optarg);

enum class DifficultyMode
{
  LEMMA_LITERAL, LEMMA_LITERAL_ALL, MODEL_CHECK,
  __MAX_VALUE = MODEL_CHECK
};
std::ostream& operator<<(std::ostream& os, DifficultyMode mode);
DifficultyMode stringToDifficultyMode(const std::string& optarg);

enum class ExtRewPrepMode
{
  OFF, USE, AGG,
  __MAX_VALUE = AGG
};
std::ostream& operator<<(std::ostream& os, ExtRewPrepMode mode);
ExtRewPrepMode stringToExtRewPrepMode(const std::string& optarg);

enum class IandMode
{
  VALUE, SUM, BITWISE,
  __MAX_VALUE = BITWISE
};
std::ostream& operator<<(std::ostream& os, IandMode mode);
IandMode stringToIandMode(const std::string& optarg);

enum class InterpolantsMode
{
  DEFAULT, ASSUMPTIONS, CONJECTURE, SHARED, ALL,
  __MAX_VALUE = ALL
};
std::ostream& operator<<(std::ostream& os, InterpolantsMode mode);
InterpolantsMode stringToInterpolantsMode(const std::string& optarg);

enum class ModelCoresMode
{
  NONE, SIMPLE, NON_IMPLIED,
  __MAX_VALUE = NON_IMPLIED
};
std::ostream& operator<<(std::ostream& os, ModelCoresMode mode);
ModelCoresMode stringToModelCoresMode(const std::string& optarg);

enum class ProofMode
{
  OFF, PP_ONLY, SAT, FULL, FULL_STRICT,
  __MAX_VALUE = FULL_STRICT
};
std::ostream& operator<<(std::ostream& os, ProofMode mode);
ProofMode stringToProofMode(const std::string& optarg);

enum class SimplificationMode
{
  NONE, BATCH,
  __MAX_VALUE = BATCH
};
std::ostream& operator<<(std::ostream& os, SimplificationMode mode);
SimplificationMode stringToSimplificationMode(const std::string& optarg);

enum class SolveBVAsIntMode
{
  OFF, SUM, IAND, BV, BITWISE,
  __MAX_VALUE = BITWISE
};
std::ostream& operator<<(std::ostream& os, SolveBVAsIntMode mode);
SolveBVAsIntMode stringToSolveBVAsIntMode(const std::string& optarg);

enum class UnsatCoresMode
{
  OFF, SAT_PROOF, ASSUMPTIONS,
  __MAX_VALUE = ASSUMPTIONS
};
std::ostream& operator<<(std::ostream& os, UnsatCoresMode mode);
UnsatCoresMode stringToUnsatCoresMode(const std::string& optarg);

  // clang-format on

#if defined(CVC5_MUZZLED) || defined(CVC5_COMPETITION_MODE)
#define DO_SEMANTIC_CHECKS_BY_DEFAULT false
#else /* CVC5_MUZZLED || CVC5_COMPETITION_MODE */
#define DO_SEMANTIC_CHECKS_BY_DEFAULT true
#endif /* CVC5_MUZZLED || CVC5_COMPETITION_MODE */

      // clang-format off
struct HolderSMT
{
  uint64_t BVAndIntegerGranularity = 1;
  double deepRestartFactor = 3.0;
  uint64_t solveIntAsBV = 0;
  uint64_t toCoreTimeout = 10000;
  DeepRestartMode deepRestartMode = DeepRestartMode::NONE;
  DifficultyMode difficultyMode = DifficultyMode::LEMMA_LITERAL_ALL;
  ExtRewPrepMode extRewPrep = ExtRewPrepMode::OFF;
  IandMode iandMode = IandMode::VALUE;
  InterpolantsMode interpolantsMode = InterpolantsMode::DEFAULT;
  ModelCoresMode modelCoresMode = ModelCoresMode::NONE;
  ProofMode proofMode = ProofMode::OFF;
  SimplificationMode simplificationMode = SimplificationMode::BATCH;
  SolveBVAsIntMode solveBVAsInt = SolveBVAsIntMode::OFF;
  UnsatCoresMode unsatCoresMode = UnsatCoresMode::OFF;
  bool abstractValues = false;
  bool abstractValuesWasSetByUser = false;
  bool ackermann = false;
  bool ackermannWasSetByUser = false;
  bool bvToIntUsePow2 = false;
  bool bvToIntUsePow2WasSetByUser = false;
  bool BVAndIntegerGranularityWasSetByUser = false;
  bool checkAbducts = false;
  bool checkAbductsWasSetByUser = false;
  bool checkInterpolants = false;
  bool checkInterpolantsWasSetByUser = false;
  bool checkModelSubsolver = true;
  bool checkModelSubsolverWasSetByUser = false;
  bool checkModels = false;
  bool checkModelsWasSetByUser = false;
  bool checkProofs = false;
  bool checkProofsWasSetByUser = false;
  bool checkSynthSol = false;
  bool checkSynthSolWasSetByUser = false;
  bool checkUnsatCores = false;
  bool checkUnsatCoresWasSetByUser = false;
  bool debugCheckModels = false;
  bool debugCheckModelsWasSetByUser = false;
  bool deepRestartModeWasSetByUser = false;
  bool deepRestartFactorWasSetByUser = false;
  bool difficultyModeWasSetByUser = false;
  bool earlyIteRemoval = false;
  bool earlyIteRemovalWasSetByUser = false;
  bool extRewPrepWasSetByUser = false;
  bool foreignTheoryRewrite = false;
  bool foreignTheoryRewriteWasSetByUser = false;
  bool iandModeWasSetByUser = false;
  bool interpolantsModeWasSetByUser = false;
  bool doITESimp = false;
  bool doITESimpWasSetByUser = false;
  bool learnedRewrite = false;
  bool learnedRewriteWasSetByUser = false;
  bool minimalUnsatCores = false;
  bool minimalUnsatCoresWasSetByUser = false;
  bool modelCoresModeWasSetByUser = false;
  bool modelVarElimUneval = true;
  bool modelVarElimUnevalWasSetByUser = false;
  bool doITESimpOnRepeat = false;
  bool doITESimpOnRepeatWasSetByUser = false;
  bool printDefs = true;
  bool printDefsWasSetByUser = false;
  bool printCoresFull = false;
  bool printCoresFullWasSetByUser = false;
  bool produceAbducts = false;
  bool produceAbductsWasSetByUser = false;
  bool produceAssertions = true;
  bool produceAssertionsWasSetByUser = false;
  bool produceAssignments = false;
  bool produceAssignmentsWasSetByUser = false;
  bool produceDifficulty = false;
  bool produceDifficultyWasSetByUser = false;
  bool produceInterpolants = false;
  bool produceInterpolantsWasSetByUser = false;
  bool produceLearnedLiterals = false;
  bool produceLearnedLiteralsWasSetByUser = false;
  bool produceModels = false;
  bool produceModelsWasSetByUser = false;
  bool produceProofs = false;
  bool produceProofsWasSetByUser = false;
  bool unsatAssumptions = false;
  bool unsatAssumptionsWasSetByUser = false;
  bool produceUnsatCores = false;
  bool produceUnsatCoresWasSetByUser = false;
  bool proofModeWasSetByUser = false;
  bool repeatSimp = false;
  bool repeatSimpWasSetByUser = false;
  bool compressItes = false;
  bool compressItesWasSetByUser = false;
  bool simplifyWithCareEnabled = false;
  bool simplifyWithCareEnabledWasSetByUser = false;
  bool simplificationModeWasSetByUser = false;
  bool simplificationBoolConstProp = false;
  bool simplificationBoolConstPropWasSetByUser = false;
  bool solveBVAsIntWasSetByUser = false;
  bool solveIntAsBVWasSetByUser = false;
  bool solveRealAsInt = false;
  bool solveRealAsIntWasSetByUser = false;
  bool sortInference = false;
  bool sortInferenceWasSetByUser = false;
  bool staticLearning = true;
  bool staticLearningWasSetByUser = false;
  bool toCoreTimeoutWasSetByUser = false;
  bool unconstrainedSimp = false;
  bool unconstrainedSimpWasSetByUser = false;
  bool unsatCoresModeWasSetByUser = false;
};
  // clang-format on

#undef DO_SEMANTIC_CHECKS_BY_DEFAULT

}  // namespace cvc5::internal::options

#endif /* CVC5__OPTIONS__SMT_H */
