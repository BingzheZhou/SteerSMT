#ifndef CVC5_PROP_CADICAL_RESTART_HANDOFF_H
#define CVC5_PROP_CADICAL_RESTART_HANDOFF_H

#include <stdexcept>
#include <string>

#include "prop/cadical/native_lemma_scope.h"
#include "prop/cadical/native_attribution_clock.h"
#include "prop/cadical/verified_lemma_observe.h"

namespace steersmt::lemmahandoff {

/**
 * Scoped shared portion of the existing MiniSAT and eager BV paired races.
 * The backend retains its native fork cleanup, verdict reduction, and method
 * for adding clauses at a controlled UNKNOWN boundary.
 */
class ForkPair
{
 public:
  template <typename Lookup>
  ForkPair(bool paired, const void* context, const Clauses& candidates, Lookup atomId)
  {
    if (!paired || !enabled())
    {
      return;
    }
    const auto& state = nativeState();
    if (state.context != context || state.token == 0)
    {
      return;
    }
    d_plan = makePlan(candidates, atomId);
    if (d_plan)
    {
      d_channel.emplace(state.token);
    }
  }

  bool open() const noexcept { return d_channel && d_channel->open(); }

  std::optional<GuidedProofAuthority> authorityFor(int candidate) const noexcept
  {
    if (candidate >= 0 && open())
    {
      return GuidedProofAuthority::create();
    }
    return std::nullopt;
  }

  // Parent-side call once after attempting the always-first unguided fork.
  void parentAfterUnguidedFork(pid_t pid) noexcept
  {
    if (!open()) return;
    if (pid > 0)
    {
      (void) d_channel->adopt(Role::Parent);
    }
    else
    {
      d_channel->close();
    }
  }

  void close() noexcept
  {
    if (open()) d_channel->close();
  }

  // Call in the newly forked child after closing other branches' inherited
  // descriptors. This establishes query-local authority before native code
  // can unwind or produce a verdict.
  void adoptChild(int candidate, bool negative, std::optional<GuidedProofAuthority>& authority)
  {
    if (!open())
    {
      return;
    }
    auto& state = nativeState();
    if (candidate < 0)
    {
      if (d_channel->adopt(Role::Unguided) == Status::Ok)
      {
        state.receiver.emplace(std::move(*d_channel));
        state.plan.emplace(std::move(*d_plan));
      }
      return;
    }
    d_channel->close();  // This fork inherited the parent's already-adopted role.
    if (authority)
    {
      authority->adoptGuidedChild();
      state.guidedAuthority.emplace(std::move(*authority));
    }
    const auto assignment = negative ? RefutedSide::Positive : RefutedSide::Negative;
    if (!mapRefutation(d_plan->clauses.at(static_cast<size_t>(candidate)), assignment,
                       state.mustHoldOnSat))
    {
      throw std::runtime_error("invalid signed branch assignment");
    }
  }

  // Set bits when the original waitpid race reaps a branch. Send only after
  // the reducer has failed to find an already available whole-query answer.
  using ProofBatch = std::array<bool, 6>;
  static void confirm(ProofBatch& proofs, std::optional<GuidedProofAuthority>& authority,
                      int candidate, bool negative, pid_t reaped, int status,
                      const std::string& verdict) noexcept
  {
    if (authority && candidate >= 0 && candidate < 3
        && authority->confirm(reaped, status, verdict))
    {
      proofs[static_cast<size_t>(candidate * 2 + (negative ? 0 : 1))] = true;
    }
  }

  template <typename Emit, typename Clock>
  void send(const ProofBatch& proofs, Emit emit, Clock now)
  {
    for (size_t i = 0; open() && i < proofs.size(); ++i)
    {
      if (!proofs[i]) continue;
      const auto side = i % 2 ? RefutedSide::Positive : RefutedSide::Negative;
      const auto stamp = now();
      const auto status = d_channel->report(d_channel->scope(), i / 2, side);
      if (status == Status::PeerClosed || status == Status::SystemError)
      {
        d_channel->close();
        break;
      }
      if (status == Status::Ok)
      {
        (void)::steersmt::attribution::emitCurrent(
            ::steersmt::attribution::Event::LEMMA_SENT, int(i/2),
            side==RefutedSide::Negative ? ::steersmt::attribution::Side::Negative
                                       : ::steersmt::attribution::Side::Positive,
            d_channel->scope());
        emit("[steersmt-lemma-handoff] SENT scope=" + std::to_string(d_channel->scope())
             + " candidate=" + std::to_string(i / 2)
             + " refuted_side=" + (side == RefutedSide::Negative ? "neg" : "pos")
             + " monotonic_ns=" + std::to_string(stamp));
      }
    }
  }

 private:
  std::optional<Channel> d_channel;
  std::optional<LiteralPlan> d_plan;
};

/**
 * Queue the first ready batch of proven clauses for a native restart.
 * An opted-in frontend may keep the authenticated receiver for one later
 * batch. Each batch can contain several proof packets.
 * The backend must request its existing controlled unwind only if poll()
 * succeeds. At the wrapper boundary commit() checks the same context, scope,
 * and literal mapping once more before invoking the backend's add callback.
 */
class RestartHandoff
{
 public:
  bool pending() const noexcept { return !d_proofs.empty(); }
  void reset() noexcept
  {
    d_proofs.clear();
    d_observedClauses.clear();
    d_restartOrdinal = 0;
  }
  unsigned restartOrdinal() const noexcept { return d_restartOrdinal; }

  template <typename Lookup>
  bool poll(const void* context, bool clean, uint64_t now, Lookup atomId,
            bool allowSecondRestart = false)
  {
    const unsigned restartLimit = allowSecondRestart ? 2 : 1;
    if (!enabled() || !clean || pending() || d_restartOrdinal >= restartLimit)
    {
      return false;
    }
    auto& state = nativeState();
    if (state.context != context || !state.receiver || !state.plan
        || now < state.nextPollNs)
    {
      return false;
    }
    state.nextPollNs = now + 2'000'000;
    for (size_t i = 0; i < ForkPair::ProofBatch{}.size(); ++i)
    {
      Proof proof;
      const auto status = state.receiver->receive(proof);
      if (status == Status::WouldBlock) break;
      if (status == Status::PeerClosed || status == Status::SystemError
          || status == Status::WrongRole)
      {
        state.receiver.reset();
        break;
      }
      if (status == Status::Ok && proof.scope == state.token
          && stillMapped(*state.plan, proof.candidate, atomId)
          && (d_restartOrdinal == 0 || introducesClause(state, proof)))
      {
        d_proofs.push_back(proof);
      }
    }
    if (!pending())
    {
      if (!state.receiver) state.plan.reset();
      return false;
    }
    ++d_restartOrdinal;
    if (d_restartOrdinal >= restartLimit) state.receiver.reset();
    return true;
  }

  template <typename Lookup, typename Add, typename Emit, typename Clock>
  size_t commit(const void* context, bool clean, Lookup atomId, Add add, Emit emit, Clock now)
  {
    auto& state = nativeState();
    auto proofs = std::exchange(d_proofs, {});
    if (proofs.empty())
    {
      return 0;
    }
    if (state.context != context || proofs.front().scope != state.token)
    {
      return 0;
    }
    auto plan = std::exchange(state.plan, std::nullopt);
    if (!clean || !plan)
    {
      state.receiver.reset();
      return 0;
    }
    for (const auto& proof : proofs)
    {
      if (proof.scope != state.token || !stillMapped(*plan, proof.candidate, atomId))
      {
        state.receiver.reset();
        return 0;  // Validate the whole batch before the first solver mutation.
      }
    }
    const auto observeRequest = ::steersmt::proofobserve::requested();
    for (const auto& proof : proofs)
    {
      Clauses clauses;
      if (!mapRefutation(plan->clauses[proof.candidate], proof.side, clauses))
      {
        throw std::runtime_error("invalid proven clause");
      }
      const auto observeChoice = ::steersmt::proofobserve::chooseCurrent(observeRequest);
      if (observeRequest != ::steersmt::proofobserve::Request::Productive)
        (void)::steersmt::proofobserve::eligible(observeChoice, proof.scope, proof.candidate,
            proof.side == RefutedSide::Negative, clauses.size(), true, true, d_restartOrdinal);
      for (auto& clause : clauses)
      {
        if (!observeChoice.suppress)
        {
          add(clause);
          state.mustHoldOnSat.push_back(std::move(clause));
        }
        else
        {
          d_observedClauses.push_back(std::move(clause));
        }
      }
      if (!observeChoice.suppress)
      {
      (void)::steersmt::attribution::emitCurrent(
          ::steersmt::attribution::Event::LEMMA_IMPORT, int(proof.candidate),
          proof.side==RefutedSide::Negative ? ::steersmt::attribution::Side::Negative
                                          : ::steersmt::attribution::Side::Positive,
          proof.scope, int(clauses.size()));
      emit("[steersmt-lemma-handoff] IMPORT scope=" + std::to_string(proof.scope)
           + " candidate=" + std::to_string(proof.candidate)
           + " refuted_side=" + (proof.side == RefutedSide::Negative ? "neg" : "pos")
           + " required_clauses=" + std::to_string(clauses.size())
           + " controlled_unwind=1"
           + " monotonic_ns=" + std::to_string(now()));
      }
    }
    // The plan is unavailable for nested callbacks while adding clauses. The
    // same receiver keeps its packet dedup bits across the controlled unwind.
    if (state.receiver && state.context == context && state.token == proofs.front().scope)
    {
      state.plan = std::move(plan);
    }
    return proofs.size();
  }

 private:
  bool introducesClause(const NativeLemmaState& state, const Proof& proof) const
  {
    Clauses consequences;
    if (!mapRefutation(state.plan->clauses[proof.candidate], proof.side, consequences))
    {
      return false;
    }
    return std::any_of(consequences.begin(), consequences.end(), [&](const auto& clause) {
      const auto same = [&](const auto& imported) {
        return std::is_permutation(
            clause.begin(), clause.end(), imported.begin(), imported.end());
      };
      return std::none_of(state.mustHoldOnSat.begin(), state.mustHoldOnSat.end(), same)
          && std::none_of(d_observedClauses.begin(), d_observedClauses.end(), same);
    });
  }

  std::vector<Proof> d_proofs;
  Clauses d_observedClauses;  // Only opt-in suppressed consequences; no SAT model guard.
  unsigned d_restartOrdinal = 0;
};

}  // namespace steersmt::lemmahandoff

#endif
