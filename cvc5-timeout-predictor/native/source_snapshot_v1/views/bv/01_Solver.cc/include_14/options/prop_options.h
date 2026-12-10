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
#ifndef CVC5__OPTIONS__PROP_H
#define CVC5__OPTIONS__PROP_H

#include "options/options.h"



namespace cvc5::internal::options {

namespace prop::longName {
  static constexpr const char* minisatDumpDimacs = "minisat-dump-dimacs";
    static constexpr const char* minisatSimpMode = "minisat-simplification";
    static constexpr const char* preRegisterMode = "preregister-mode";
    static constexpr const char* satRandomFreq = "random-freq";
    static constexpr const char* satRestartFirst = "restart-int-base";
    static constexpr const char* satRestartInc = "restart-int-inc";
    static constexpr const char* satRandomSeed = "sat-random-seed";
    static constexpr const char* satSolver = "sat-solver";
}

enum class MinisatSimpMode
{
  ALL, CLAUSE_ELIM, NONE,
  __MAX_VALUE = NONE
};
std::ostream& operator<<(std::ostream& os, MinisatSimpMode mode);
MinisatSimpMode stringToMinisatSimpMode(const std::string& optarg);

enum class PreRegisterMode
{
  EAGER, LAZY,
  __MAX_VALUE = LAZY
};
std::ostream& operator<<(std::ostream& os, PreRegisterMode mode);
PreRegisterMode stringToPreRegisterMode(const std::string& optarg);

enum class SatSolverMode
{
  MINISAT, CADICAL,
  __MAX_VALUE = CADICAL
};
std::ostream& operator<<(std::ostream& os, SatSolverMode mode);
SatSolverMode stringToSatSolverMode(const std::string& optarg);

  // clang-format on

#if defined(CVC5_MUZZLED) || defined(CVC5_COMPETITION_MODE)
#define DO_SEMANTIC_CHECKS_BY_DEFAULT false
#else /* CVC5_MUZZLED || CVC5_COMPETITION_MODE */
#define DO_SEMANTIC_CHECKS_BY_DEFAULT true
#endif /* CVC5_MUZZLED || CVC5_COMPETITION_MODE */

      // clang-format off
struct HolderPROP
{
  double satRandomFreq = 0.0;
  uint64_t satRestartFirst = 25;
  double satRestartInc = 3.0;
  uint64_t satRandomSeed = 0;
  double satVarDecay = 0.95;
  double satClauseDecay = 0.999;
  MinisatSimpMode minisatSimpMode = MinisatSimpMode::ALL;
  PreRegisterMode preRegisterMode = PreRegisterMode::EAGER;
  SatSolverMode satSolver = SatSolverMode::MINISAT;
  bool minisatDumpDimacs = false;
  bool minisatDumpDimacsWasSetByUser = false;
  bool minisatSimpModeWasSetByUser = false;
  bool preRegisterModeWasSetByUser = false;
  bool satRandomFreqWasSetByUser = false;
  bool satRestartFirstWasSetByUser = false;
  bool satRestartIncWasSetByUser = false;
  bool satRandomSeedWasSetByUser = false;
  bool satSolverWasSetByUser = false;
  bool satVarDecayWasSetByUser = false;
  bool satClauseDecayWasSetByUser = false;
};
  // clang-format on

#undef DO_SEMANTIC_CHECKS_BY_DEFAULT

}  // namespace cvc5::internal::options

#endif /* CVC5__OPTIONS__PROP_H */
