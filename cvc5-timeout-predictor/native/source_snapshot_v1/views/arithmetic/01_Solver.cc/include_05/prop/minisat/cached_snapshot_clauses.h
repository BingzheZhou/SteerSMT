#ifndef CVC5_PROP_MINISAT_CACHED_SNAPSHOT_CLAUSES_H
#define CVC5_PROP_MINISAT_CACHED_SNAPSHOT_CLAUSES_H

// Request-local observation only. The caller owns the native-variable/Node
// identity and cached Boolean-type check. Text is an already displayed complete
// positive atom, never an independently supplied lemma or a trusted certificate.
#include <array>
#include <climits>
#include <cstddef>
#include <ostream>
#include <string_view>

namespace steersmt::cached_snapshot_clauses {
inline constexpr const char* environment = "CVC5_STEER_MINISAT_CACHED_CLAUSE_CONTEXT";
inline bool enabled(const char* value) noexcept
{ return value && value[0]=='1' && value[1]=='\0'; }
inline constexpr std::size_t maxAtomBytes=2000, maxClauseLiterals=12;

enum class Outcome : std::size_t {
  Exported, InvalidReference, InactiveOrEmpty, WidthLimit, LiteralReadLimit,
  AllocatorExtent, InvalidVariable, EliminatedLiteral, UnmappedLiteral,
  CachedMappingMismatch, Irrelevant, StructuralRequestNodes,
  StructuralLiteralNodes, StructuralUnknownVariable, StructuralNumericWidth,
  StructuralUnsupportedKind, StructuralShapeOrEdges, NonBoolean,
  RenderLimitOrFailure, DuplicateText, Count
};
inline constexpr std::size_t outcomeCount=static_cast<std::size_t>(Outcome::Count);
inline constexpr std::array<const char*,outcomeCount> outcomeNames{{
  "exported", "invalid_reference", "inactive_or_empty", "width_limit", "literal_read_limit",
  "allocator_extent", "invalid_variable", "eliminated_literal", "unmapped_literal",
  "cached_mapping_mismatch", "irrelevant", "structural_request_nodes",
  "structural_literal_nodes", "structural_unknown_variable", "structural_numeric_width",
  "structural_unsupported_kind", "structural_shape_or_edges", "non_boolean",
  "render_limit_or_failure", "duplicate_text"
}};
struct Counters {
  std::array<std::size_t,outcomeCount> outcomes{};
  std::size_t referenceCalls=0,duplicateRefs=0,afterStop=0;
  std::size_t selectedLiteralMatches=0,cachedLiteralMatches=0;
  std::size_t cachedTypeFallbacks=0,cachedTextFallbacks=0,exportedCachedLiterals=0;
  void record(Outcome value) noexcept { ++outcomes[static_cast<std::size_t>(value)]; }
  std::size_t countedReferences()const noexcept
  { std::size_t n=0;for(auto x:outcomes)n+=x;return n; }
};

inline bool validCachedLiteral(std::string_view positive,int signedVariable) noexcept
{
  return signedVariable!=0 && signedVariable!=INT_MIN && !positive.empty()
      && positive.size()<=maxAtomBytes && positive.find('\0')==std::string_view::npos;
}
inline bool writeCachedLiteral(std::ostream& out,std::string_view positive,int signedVariable)
{
  if(!validCachedLiteral(positive,signedVariable))return false;
  if(signedVariable<0)out<<"(not ";
  out.write(positive.data(),static_cast<std::streamsize>(positive.size()));
  if(signedVariable<0)out<<')';
  return bool(out);
}

// A caller must commit the buffer only on true and with its original byte cap
// intact. A missing literal fails the WHOLE clause; no projection is emitted.
template<class Emit>
bool writeCompleteClause(std::ostream& out,std::size_t count,Emit&& emit)
{
  if(!count||count>maxClauseLiterals)return false;
  if(count>1)out<<"(or";
  for(std::size_t i=0;i<count;++i){
    if(count>1)out<<' ';
    if(!emit(i,out))return false;
  }
  if(count>1)out<<')';
  return bool(out);
}
} // namespace steersmt::cached_snapshot_clauses
#endif
