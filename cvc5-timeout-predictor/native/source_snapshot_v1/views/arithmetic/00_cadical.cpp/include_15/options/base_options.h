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
#ifndef CVC5__OPTIONS__BASE_H
#define CVC5__OPTIONS__BASE_H

#include "options/options.h"

#include "options/language.h"
#include "options/managed_streams.h"
#include <bitset>
#include <iostream>

namespace cvc5::internal::options {

namespace base::longName {
  static constexpr const char* err = "err";
    static constexpr const char* in = "in";
    static constexpr const char* incrementalSolving = "incremental";
    static constexpr const char* inputLanguage = "lang";
    static constexpr const char* out = "out";
    static constexpr const char* parseOnly = "parse-only";
    static constexpr const char* pluginNotifySatClauseInSolve = "plugin-notify-sat-clause-in-solve";
    static constexpr const char* pluginShareSkolems = "plugin-share-skolems";
    static constexpr const char* preprocessOnly = "preprocess-only";
    static constexpr const char* cumulativeResourceLimit = "rlimit";
    static constexpr const char* perCallResourceLimit = "rlimit-per";
    static constexpr const char* safeMode = "safe-mode";
    static constexpr const char* statistics = "stats";
    static constexpr const char* statisticsAll = "stats-all";
    static constexpr const char* statisticsEveryQuery = "stats-every-query";
    static constexpr const char* statisticsInternal = "stats-internal";
    static constexpr const char* cumulativeMillisecondLimit = "tlimit";
    static constexpr const char* perCallMillisecondLimit = "tlimit-per";
    static constexpr const char* verbosity = "verbosity";
}

enum class OutputTag
{
  NONE, INST, INST_STRATEGY, ORACLES, SYGUS, SYGUS_GRAMMAR, SYGUS_ENUMERATOR,
  SYGUS_SOL_GTERM, TRIGGER, RAW_BENCHMARK, LEARNED_LITS, SUBS, POST_ASSERTS,
  PRE_ASSERTS, DEEP_RESTART, INCOMPLETE, LEMMAS, TRUSTED_PROOF_STEPS,
  TIMEOUT_CORE_BENCHMARK, UNSAT_CORE_BENCHMARK, UNSAT_CORE_LEMMAS_BENCHMARK,
  UNSAT_CORE_LEMMAS, PORTFOLIO, BLOCK_MODEL, OPTIONS_AUTO, RARE_DB,
  RARE_DB_EXPERT, NORMALIZE,
  __MAX_VALUE = NORMALIZE
};
std::ostream& operator<<(std::ostream& os, OutputTag mode);
OutputTag stringToOutputTag(const std::string& optarg);

enum class SafeMode
{
  UNRESTRICTED, SAFE, STABLE,
  __MAX_VALUE = STABLE
};
std::ostream& operator<<(std::ostream& os, SafeMode mode);
SafeMode stringToSafeMode(const std::string& optarg);

  // clang-format on

#if defined(CVC5_MUZZLED) || defined(CVC5_COMPETITION_MODE)
#define DO_SEMANTIC_CHECKS_BY_DEFAULT false
#else /* CVC5_MUZZLED || CVC5_COMPETITION_MODE */
#define DO_SEMANTIC_CHECKS_BY_DEFAULT true
#endif /* CVC5_MUZZLED || CVC5_COMPETITION_MODE */

      // clang-format off
struct HolderBASE
{
  uint64_t cumulativeResourceLimit = 0;
  uint64_t perCallResourceLimit = 0;
  uint64_t cumulativeMillisecondLimit = 0;
  uint64_t perCallMillisecondLimit = 0;
  int64_t verbosity = 0;
  ManagedErr err = {};
  ManagedIn in = {};
  Language inputLanguage = Language::LANG_AUTO;
  ManagedOut out = {};
  SafeMode safeMode = SafeMode::UNRESTRICTED;
  std::bitset<static_cast<size_t>(OutputTag::__MAX_VALUE)+1> outputTagHolder = {};
  std::vector<std::string> resourceWeightHolder = {};
  bool errWasSetByUser = false;
  bool inWasSetByUser = false;
  bool incrementalSolving = true;
  bool incrementalSolvingWasSetByUser = false;
  bool inputLanguageWasSetByUser = false;
  bool outWasSetByUser = false;
  bool parseOnly = false;
  bool parseOnlyWasSetByUser = false;
  bool pluginNotifySatClauseInSolve = true;
  bool pluginNotifySatClauseInSolveWasSetByUser = false;
  bool pluginShareSkolems = true;
  bool pluginShareSkolemsWasSetByUser = false;
  bool preprocessOnly = false;
  bool preprocessOnlyWasSetByUser = false;
  bool cumulativeResourceLimitWasSetByUser = false;
  bool perCallResourceLimitWasSetByUser = false;
  bool safeModeWasSetByUser = false;
  bool statistics = false;
  bool statisticsWasSetByUser = false;
  bool statisticsAll = false;
  bool statisticsAllWasSetByUser = false;
  bool statisticsEveryQuery = false;
  bool statisticsEveryQueryWasSetByUser = false;
  bool statisticsInternal = false;
  bool statisticsInternalWasSetByUser = false;
  bool cumulativeMillisecondLimitWasSetByUser = false;
  bool perCallMillisecondLimitWasSetByUser = false;
  bool verbosityWasSetByUser = false;
  bool outputTagHolderWasSetByUser = false;
  bool resourceWeightHolderWasSetByUser = false;
};
  // clang-format on

#undef DO_SEMANTIC_CHECKS_BY_DEFAULT

}  // namespace cvc5::internal::options

#endif /* CVC5__OPTIONS__BASE_H */
