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
#ifndef CVC5__OPTIONS__PRINTER_H
#define CVC5__OPTIONS__PRINTER_H

#include "options/options.h"

#include "options/language.h"

namespace cvc5::internal::options {

namespace printer::longName {
  static constexpr const char* bvPrintConstsAsIndexedSymbols = "bv-print-consts-as-indexed-symbols";
    static constexpr const char* dagThresh = "dag-thresh";
    static constexpr const char* nodeDepth = "expr-depth";
    static constexpr const char* flattenHOChains = "flatten-ho-chains";
    static constexpr const char* modelUninterpPrint = "model-u-print";
    static constexpr const char* outputLanguage = "output-lang";
    static constexpr const char* printArithLitToken = "print-arith-lit-token";
    static constexpr const char* printSkolemDefinitions = "print-skolem-definitions";
}

enum class ModelUninterpPrintMode
{
  DeclSortAndFun, DeclFun, Datatype, None,
  __MAX_VALUE = None
};
std::ostream& operator<<(std::ostream& os, ModelUninterpPrintMode mode);
ModelUninterpPrintMode stringToModelUninterpPrintMode(const std::string& optarg);

  // clang-format on

#if defined(CVC5_MUZZLED) || defined(CVC5_COMPETITION_MODE)
#define DO_SEMANTIC_CHECKS_BY_DEFAULT false
#else /* CVC5_MUZZLED || CVC5_COMPETITION_MODE */
#define DO_SEMANTIC_CHECKS_BY_DEFAULT true
#endif /* CVC5_MUZZLED || CVC5_COMPETITION_MODE */

      // clang-format off
struct HolderPRINTER
{
  int64_t dagThresh = 1;
  int64_t nodeDepth = -1;
  ModelUninterpPrintMode modelUninterpPrint = ModelUninterpPrintMode::None;
  Language outputLanguage = Language::LANG_AUTO;
  bool bvPrintConstsAsIndexedSymbols = false;
  bool bvPrintConstsAsIndexedSymbolsWasSetByUser = false;
  bool dagThreshWasSetByUser = false;
  bool nodeDepthWasSetByUser = false;
  bool flattenHOChains = false;
  bool flattenHOChainsWasSetByUser = false;
  bool modelUninterpPrintWasSetByUser = false;
  bool outputLanguageWasSetByUser = false;
  bool printArithLitToken = false;
  bool printArithLitTokenWasSetByUser = false;
  bool printSkolemDefinitions = false;
  bool printSkolemDefinitionsWasSetByUser = false;
};
  // clang-format on

#undef DO_SEMANTIC_CHECKS_BY_DEFAULT

}  // namespace cvc5::internal::options

#endif /* CVC5__OPTIONS__PRINTER_H */
