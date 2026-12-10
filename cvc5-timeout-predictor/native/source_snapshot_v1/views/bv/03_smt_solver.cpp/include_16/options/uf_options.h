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
#ifndef CVC5__OPTIONS__UF_H
#define CVC5__OPTIONS__UF_H

#include "options/options.h"



namespace cvc5::internal::options {

namespace uf::longName {
  static constexpr const char* eagerArithBvConv = "eager-arith-bv-conv";
    static constexpr const char* modelBasedArithBvConv = "model-based-arith-bv-conv";
    static constexpr const char* ufSymmetryBreaker = "symmetry-breaker";
    static constexpr const char* ufCardExp = "uf-card-exp";
    static constexpr const char* ufHoExp = "uf-ho-exp";
    static constexpr const char* ufHoExt = "uf-ho-ext";
    static constexpr const char* ufHoLambdaQe = "uf-lambda-qe";
    static constexpr const char* ufHoLazyLambdaLift = "uf-lazy-ll";
    static constexpr const char* ufssMode = "uf-ss";
    static constexpr const char* ufssAbortCardinality = "uf-ss-abort-card";
    static constexpr const char* ufssFairness = "uf-ss-fair";
    static constexpr const char* ufssFairnessMonotone = "uf-ss-fair-monotone";
}

enum class UfssMode
{
  FULL, NO_MINIMAL, NONE,
  __MAX_VALUE = NONE
};
std::ostream& operator<<(std::ostream& os, UfssMode mode);
UfssMode stringToUfssMode(const std::string& optarg);

  // clang-format on

#if defined(CVC5_MUZZLED) || defined(CVC5_COMPETITION_MODE)
#define DO_SEMANTIC_CHECKS_BY_DEFAULT false
#else /* CVC5_MUZZLED || CVC5_COMPETITION_MODE */
#define DO_SEMANTIC_CHECKS_BY_DEFAULT true
#endif /* CVC5_MUZZLED || CVC5_COMPETITION_MODE */

      // clang-format off
struct HolderUF
{
  int64_t ufssAbortCardinality = -1;
  UfssMode ufssMode = UfssMode::FULL;
  bool eagerArithBvConv = false;
  bool eagerArithBvConvWasSetByUser = false;
  bool modelBasedArithBvConv = false;
  bool modelBasedArithBvConvWasSetByUser = false;
  bool ufSymmetryBreaker = true;
  bool ufSymmetryBreakerWasSetByUser = false;
  bool ufCardExp = true;
  bool ufCardExpWasSetByUser = false;
  bool ufHoExp = true;
  bool ufHoExpWasSetByUser = false;
  bool ufHoExt = true;
  bool ufHoExtWasSetByUser = false;
  bool ufHoLambdaQe = false;
  bool ufHoLambdaQeWasSetByUser = false;
  bool ufHoLazyLambdaLift = true;
  bool ufHoLazyLambdaLiftWasSetByUser = false;
  bool ufssModeWasSetByUser = false;
  bool ufssAbortCardinalityWasSetByUser = false;
  bool ufssFairness = true;
  bool ufssFairnessWasSetByUser = false;
  bool ufssFairnessMonotone = false;
  bool ufssFairnessMonotoneWasSetByUser = false;
};
  // clang-format on

#undef DO_SEMANTIC_CHECKS_BY_DEFAULT

}  // namespace cvc5::internal::options

#endif /* CVC5__OPTIONS__UF_H */
