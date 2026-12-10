#ifndef CVC5_PROP_CADICAL_NATIVE_LEMMA_SCOPE_H
#define CVC5_PROP_CADICAL_NATIVE_LEMMA_SCOPE_H

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>

#include "prop/cadical/guided_proof_authority.h"
#include "prop/cadical/lemma_handoff.h"

namespace steersmt::lemmahandoff {

using Clauses = std::vector<std::vector<int>>;

struct LiteralPlan
{
  Clauses clauses;
  // Each entry is the native theory atom ID for the corresponding signed SAT
  // variable at this fork. SAT trail decisions are never part of this plan.
  std::vector<std::vector<uint64_t>> atomIds;
};

template <typename Lookup>
std::optional<LiteralPlan> makePlan(const Clauses& clauses, Lookup atomId)
{
  if (clauses.empty() || clauses.size() > 3)
  {
    return std::nullopt;
  }
  LiteralPlan plan{clauses, {}};
  for (const auto& clause : clauses)
  {
    if (clause.empty() || clause.size() > 4)
    {
      return std::nullopt;
    }
    auto& ids = plan.atomIds.emplace_back();
    for (const int literal : clause)
    {
      if (literal == 0 || literal == std::numeric_limits<int>::min())
      {
        return std::nullopt;
      }
      const auto id = atomId(std::abs(literal));
      if (!id)
      {
        return std::nullopt;
      }
      ids.push_back(*id);
    }
  }
  return plan;
}

template <typename Lookup>
bool stillMapped(const LiteralPlan& plan, size_t candidate, Lookup atomId)
{
  if (candidate >= plan.clauses.size())
  {
    return false;
  }
  const auto& clause = plan.clauses[candidate];
  const auto& ids = plan.atomIds[candidate];
  for (size_t index = 0; index < clause.size(); ++index)
  {
    if (atomId(std::abs(clause[index])) != ids[index])
    {
      return false;
    }
  }
  return true;
}

inline bool enabled() noexcept
{
  static const bool value = [] {
    const char* configured = std::getenv("CVC5_STEER_LEMMA_HANDOFF");
    return configured && std::strcmp(configured, "1") == 0;
  }();
  return value;
}

struct NativeLemmaState
{
  const void* context = nullptr;
  uint64_t nextToken = 0;
  uint64_t token = 0;
  uint64_t nextPollNs = 0;
  std::optional<Channel> receiver;
  std::optional<LiteralPlan> plan;
  Clauses mustHoldOnSat;
  std::optional<GuidedProofAuthority> guidedAuthority;
  bool definitiveNativeUnsat = false;

  void closeSearch() noexcept
  {
    context = nullptr;
    token = 0;
    nextPollNs = 0;
    receiver.reset();
    plan.reset();
    mustHoldOnSat.clear();
  }

  void revokeAuthority() noexcept
  {
    guidedAuthority.reset();
    definitiveNativeUnsat = false;
  }
};

inline NativeLemmaState& nativeState()
{
  static thread_local NativeLemmaState state;
  return state;
}

/**
 * Bind one nonincremental, assumption-free native solve. A second native
 * invocation (including a nested or ineligible one) retires earlier evidence.
 */
class NativeSolveGuard
{
 public:
  NativeSolveGuard(const void* context, bool allowed) noexcept
  {
    if (!enabled())
    {
      return;
    }
    auto& state = nativeState();
    state.closeSearch();
    state.revokeAuthority();
    if (context && allowed && state.nextToken != std::numeric_limits<uint64_t>::max())
    {
      d_token = state.token = ++state.nextToken;
      state.context = context;
    }
  }

  NativeSolveGuard(const NativeSolveGuard&) = delete;
  NativeSolveGuard& operator=(const NativeSolveGuard&) = delete;

  void noteNativeResult(bool definitiveUnsat) noexcept
  {
    if (d_token != 0 && nativeState().token == d_token)
    {
      nativeState().definitiveNativeUnsat = definitiveUnsat;
    }
  }

  ~NativeSolveGuard()
  {
    if (d_token != 0 && nativeState().token == d_token)
    {
      auto& state = nativeState();
      state.closeSearch();
      if (!state.definitiveNativeUnsat)
      {
        state.revokeAuthority();
      }
    }
  }

 private:
  uint64_t d_token = 0;
};

// Called through one exported wrapper only after successful public plain
// check-sat. An UNSAT from a limited native SAT strategy cannot authorize it.
inline void recordFinalResult(bool definitivePlainUnsat) noexcept
{
  if (!enabled())
  {
    return;
  }
  auto& state = nativeState();
  if (state.guidedAuthority)
  {
    state.guidedAuthority->recordFinalCommandResult(
        definitivePlainUnsat && state.definitiveNativeUnsat && state.token == 0);
    state.revokeAuthority();
  }
}

template <typename LiteralIsTrue>
bool satSatisfies(const void* context, LiteralIsTrue literalIsTrue)
{
  if (!enabled())
  {
    return true;
  }
  auto& state = nativeState();
  if (state.context != context)
  {
    return true;
  }
  return std::all_of(state.mustHoldOnSat.begin(), state.mustHoldOnSat.end(),
                     [&](const auto& clause) {
                       return std::any_of(clause.begin(), clause.end(), literalIsTrue);
                     });
}

}  // namespace steersmt::lemmahandoff

#endif
