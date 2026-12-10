#ifndef STEERSMT_NATIVE_CONTEXT_H
#define STEERSMT_NATIVE_CONTEXT_H

// Request-local metadata only. Included by the private client/frontend code;
// no solver class member, process-start initializer, or cross-callback Node.
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace steersmt::native_context {
struct Settings { bool valid; bool enabled; };
constexpr Settings parse(const char* raw) noexcept
{
  if (!raw) return {true, false};
  if (raw[0] == '0' && raw[1] == '\0') return {true, false};
  if (raw[0] == '1' && raw[1] == '\0') return {true, true};
  return {false, false};
}
constexpr const char* invalidReason() noexcept
{ return "invalid CVC5_STEER_NATIVE_CONTEXT: expected exactly 0 or 1"; }

inline constexpr std::size_t maxAtoms = 80;
inline constexpr std::size_t maxClauseRefs = 256;
inline constexpr std::size_t maxLiteralReads = 1024;
inline constexpr std::size_t maxClauses = 12;
inline constexpr std::size_t maxClauseLiterals = 12;
inline constexpr std::size_t maxClauseTextBytes = 4096;

enum class Backend { Unknown, MiniSatCdclt, CaDiCaLCdclt, EagerBv };
enum class AtomList { Assigned, Unassigned };
enum class ReasonKind {
  Unknown, Unassigned, DecisionOrUnit, NativeClause, LazyTheory, NativeAssignment
};
enum class DatabaseKind { Persistent, Removable };

struct AtomMetadata {
  // Index into the ORIGINAL currentAssignment/unassignedAtoms vector selected
  // for this request. No extra atom text, declarations, or allowed atoms.
  AtomList list = AtomList::Unassigned;
  std::size_t index = 0;
  std::int64_t nativeVariable = -1;
  std::optional<bool> value;
  std::optional<std::uint64_t> decisionLevel;
  std::optional<std::int64_t> userScope;
  std::optional<std::int64_t> introScope;
  ReasonKind reasonKind = ReasonKind::Unknown;
  std::optional<double> activity;
};

struct ClauseContext {
  // Every original native literal is mapped, including its sign. A clause
  // with one unavailable/oversize literal is excluded as a whole.
  std::string smtlib;
  DatabaseKind databaseKind = DatabaseKind::Persistent;
  std::int64_t userScope = 0;
  bool selectedAtomReason = false;
};

struct Snapshot {
  bool requested = false;
  Backend backend = Backend::Unknown;
  bool atomMetadataAvailable = false;
  bool clauseContextAvailable = false;
  std::size_t allowedAtomCount = 0;
  std::vector<AtomMetadata> atoms;
  std::vector<ClauseContext> clauses;
  // Missing means not exposed/not collected, rather than observed zero.
  std::optional<std::size_t> clauseRefsScanned;
  std::optional<std::size_t> literalReads;
  std::optional<std::size_t> clauseTextBytes;
  std::optional<std::size_t> incompleteClausesSkipped;
  std::optional<std::size_t> oversizeClausesSkipped;
};

constexpr const char* name(Backend x) noexcept
{
  switch (x) {
    case Backend::MiniSatCdclt: return "minisat_cdclt";
    case Backend::CaDiCaLCdclt: return "cadical_cdclt";
    case Backend::EagerBv: return "eager_bv";
    default: return "unknown";
  }
}
constexpr const char* name(ReasonKind x) noexcept
{
  switch (x) {
    case ReasonKind::Unassigned: return "unassigned";
    case ReasonKind::DecisionOrUnit: return "decision_or_unit";
    case ReasonKind::NativeClause: return "native_clause";
    case ReasonKind::LazyTheory: return "lazy_theory_not_materialized";
    case ReasonKind::NativeAssignment: return "native_assignment_origin_unknown";
    default: return "unknown";
  }
}
constexpr const char* name(DatabaseKind x) noexcept
{ return x == DatabaseKind::Removable ? "removable" : "persistent"; }
}  // namespace steersmt::native_context
#endif
