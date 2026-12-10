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
#ifndef CVC5__OPTIONS__DATATYPES_H
#define CVC5__OPTIONS__DATATYPES_H

#include "options/options.h"



namespace cvc5::internal::options {

namespace datatypes::longName {
  static constexpr const char* cdtBisimilar = "cdt-bisimilar";
    static constexpr const char* datatypesExp = "datatypes-exp";
    static constexpr const char* dtBinarySplit = "dt-binary-split";
    static constexpr const char* dtBlastSplits = "dt-blast-splits";
    static constexpr const char* dtCyclic = "dt-cyclic";
    static constexpr const char* dtInferAsLemmas = "dt-infer-as-lemmas";
    static constexpr const char* dtNestedRec = "dt-nested-rec";
    static constexpr const char* dtPoliteOptimize = "dt-polite-optimize";
    static constexpr const char* dtSharedSelectors = "dt-share-sel";
    static constexpr const char* sygusAbortSize = "sygus-abort-size";
    static constexpr const char* sygusFair = "sygus-fair";
    static constexpr const char* sygusFairMax = "sygus-fair-max";
    static constexpr const char* sygusRewriter = "sygus-rewriter";
    static constexpr const char* sygusSimpleSymBreak = "sygus-simple-sym-break";
    static constexpr const char* sygusSymBreakLazy = "sygus-sym-break-lazy";
    static constexpr const char* sygusSymBreakPbe = "sygus-sym-break-pbe";
    static constexpr const char* sygusSymBreakRlv = "sygus-sym-break-rlv";
}

enum class SygusFairMode
{
  DIRECT, DT_SIZE, DT_HEIGHT_PRED, DT_SIZE_PRED, NONE,
  __MAX_VALUE = NONE
};
std::ostream& operator<<(std::ostream& os, SygusFairMode mode);
SygusFairMode stringToSygusFairMode(const std::string& optarg);

enum class SygusRewriterMode
{
  NONE, BASIC, EXTENDED,
  __MAX_VALUE = EXTENDED
};
std::ostream& operator<<(std::ostream& os, SygusRewriterMode mode);
SygusRewriterMode stringToSygusRewriterMode(const std::string& optarg);

enum class SygusSimpleSymBreakMode
{
  NONE, BASIC, AGG,
  __MAX_VALUE = AGG
};
std::ostream& operator<<(std::ostream& os, SygusSimpleSymBreakMode mode);
SygusSimpleSymBreakMode stringToSygusSimpleSymBreakMode(const std::string& optarg);

  // clang-format on

#if defined(CVC5_MUZZLED) || defined(CVC5_COMPETITION_MODE)
#define DO_SEMANTIC_CHECKS_BY_DEFAULT false
#else /* CVC5_MUZZLED || CVC5_COMPETITION_MODE */
#define DO_SEMANTIC_CHECKS_BY_DEFAULT true
#endif /* CVC5_MUZZLED || CVC5_COMPETITION_MODE */

      // clang-format off
struct HolderDATATYPES
{
  int64_t sygusAbortSize = -1;
  SygusFairMode sygusFair = SygusFairMode::DT_SIZE;
  SygusRewriterMode sygusRewriter = SygusRewriterMode::EXTENDED;
  SygusSimpleSymBreakMode sygusSimpleSymBreak = SygusSimpleSymBreakMode::AGG;
  bool cdtBisimilar = true;
  bool cdtBisimilarWasSetByUser = false;
  bool datatypesExp = true;
  bool datatypesExpWasSetByUser = false;
  bool dtBinarySplit = false;
  bool dtBinarySplitWasSetByUser = false;
  bool dtBlastSplits = false;
  bool dtBlastSplitsWasSetByUser = false;
  bool dtCyclic = true;
  bool dtCyclicWasSetByUser = false;
  bool dtInferAsLemmas = false;
  bool dtInferAsLemmasWasSetByUser = false;
  bool dtNestedRec = false;
  bool dtNestedRecWasSetByUser = false;
  bool dtPoliteOptimize = true;
  bool dtPoliteOptimizeWasSetByUser = false;
  bool dtSharedSelectors = false;
  bool dtSharedSelectorsWasSetByUser = false;
  bool sygusAbortSizeWasSetByUser = false;
  bool sygusFairWasSetByUser = false;
  bool sygusFairMax = true;
  bool sygusFairMaxWasSetByUser = false;
  bool sygusRewriterWasSetByUser = false;
  bool sygusSimpleSymBreakWasSetByUser = false;
  bool sygusSymBreakLazy = true;
  bool sygusSymBreakLazyWasSetByUser = false;
  bool sygusSymBreakPbe = true;
  bool sygusSymBreakPbeWasSetByUser = false;
  bool sygusSymBreakRlv = true;
  bool sygusSymBreakRlvWasSetByUser = false;
};
  // clang-format on

#undef DO_SEMANTIC_CHECKS_BY_DEFAULT

}  // namespace cvc5::internal::options

#endif /* CVC5__OPTIONS__DATATYPES_H */
