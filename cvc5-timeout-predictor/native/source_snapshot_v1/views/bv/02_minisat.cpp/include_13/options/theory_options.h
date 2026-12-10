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
#ifndef CVC5__OPTIONS__THEORY_H
#define CVC5__OPTIONS__THEORY_H

#include "options/options.h"



namespace cvc5::internal::options {

namespace theory::longName {
  static constexpr const char* assignFunctionValues = "assign-function-values";
    static constexpr const char* condenseFunctionValues = "condense-function-values";
    static constexpr const char* conflictProcessMode = "conflict-process";
    static constexpr const char* defaultFunctionValueMode = "default-function-value-mode";
    static constexpr const char* eeMode = "ee-mode";
    static constexpr const char* lemmaInprocess = "lemma-inprocess";
    static constexpr const char* lemmaInprocessInferEqLit = "lemma-inprocess-infer-eq-lit";
    static constexpr const char* lemmaInprocessSubsMode = "lemma-inprocess-subs";
    static constexpr const char* relevanceFilter = "relevance-filter";
    static constexpr const char* tcMode = "tc-mode";
    static constexpr const char* theoryOfMode = "theoryof-mode";
}

enum class ConflictProcessMode
{
  NONE, MINIMIZE, MINIMIZE_EXT,
  __MAX_VALUE = MINIMIZE_EXT
};
std::ostream& operator<<(std::ostream& os, ConflictProcessMode mode);
ConflictProcessMode stringToConflictProcessMode(const std::string& optarg);

enum class DefaultFunctionValueMode
{
  FIRST, FIRST_ENUM, HOLE,
  __MAX_VALUE = HOLE
};
std::ostream& operator<<(std::ostream& os, DefaultFunctionValueMode mode);
DefaultFunctionValueMode stringToDefaultFunctionValueMode(const std::string& optarg);

enum class EqEngineMode
{
  DISTRIBUTED, CENTRAL,
  __MAX_VALUE = CENTRAL
};
std::ostream& operator<<(std::ostream& os, EqEngineMode mode);
EqEngineMode stringToEqEngineMode(const std::string& optarg);

enum class LemmaInprocessMode
{
  FULL, LIGHT, NONE,
  __MAX_VALUE = NONE
};
std::ostream& operator<<(std::ostream& os, LemmaInprocessMode mode);
LemmaInprocessMode stringToLemmaInprocessMode(const std::string& optarg);

enum class LemmaInprocessSubsMode
{
  ALL, SIMPLE,
  __MAX_VALUE = SIMPLE
};
std::ostream& operator<<(std::ostream& os, LemmaInprocessSubsMode mode);
LemmaInprocessSubsMode stringToLemmaInprocessSubsMode(const std::string& optarg);

enum class TcMode
{
  CARE_GRAPH,
  __MAX_VALUE = CARE_GRAPH
};
std::ostream& operator<<(std::ostream& os, TcMode mode);
TcMode stringToTcMode(const std::string& optarg);

enum class TheoryOfMode
{
  THEORY_OF_TYPE_BASED, THEORY_OF_TERM_BASED,
  __MAX_VALUE = THEORY_OF_TERM_BASED
};
std::ostream& operator<<(std::ostream& os, TheoryOfMode mode);
TheoryOfMode stringToTheoryOfMode(const std::string& optarg);

  // clang-format on

#if defined(CVC5_MUZZLED) || defined(CVC5_COMPETITION_MODE)
#define DO_SEMANTIC_CHECKS_BY_DEFAULT false
#else /* CVC5_MUZZLED || CVC5_COMPETITION_MODE */
#define DO_SEMANTIC_CHECKS_BY_DEFAULT true
#endif /* CVC5_MUZZLED || CVC5_COMPETITION_MODE */

      // clang-format off
struct HolderTHEORY
{
  ConflictProcessMode conflictProcessMode = ConflictProcessMode::NONE;
  DefaultFunctionValueMode defaultFunctionValueMode = DefaultFunctionValueMode::FIRST;
  EqEngineMode eeMode = EqEngineMode::DISTRIBUTED;
  LemmaInprocessMode lemmaInprocess = LemmaInprocessMode::NONE;
  LemmaInprocessSubsMode lemmaInprocessSubsMode = LemmaInprocessSubsMode::SIMPLE;
  TcMode tcMode = TcMode::CARE_GRAPH;
  TheoryOfMode theoryOfMode = TheoryOfMode::THEORY_OF_TYPE_BASED;
  bool assignFunctionValues = true;
  bool assignFunctionValuesWasSetByUser = false;
  bool condenseFunctionValues = true;
  bool condenseFunctionValuesWasSetByUser = false;
  bool conflictProcessModeWasSetByUser = false;
  bool defaultFunctionValueModeWasSetByUser = false;
  bool eeModeWasSetByUser = false;
  bool lemmaInprocessWasSetByUser = false;
  bool lemmaInprocessInferEqLit = false;
  bool lemmaInprocessInferEqLitWasSetByUser = false;
  bool lemmaInprocessSubsModeWasSetByUser = false;
  bool relevanceFilter = false;
  bool relevanceFilterWasSetByUser = false;
  bool tcModeWasSetByUser = false;
  bool theoryOfModeWasSetByUser = false;
};
  // clang-format on

#undef DO_SEMANTIC_CHECKS_BY_DEFAULT

}  // namespace cvc5::internal::options

#endif /* CVC5__OPTIONS__THEORY_H */
