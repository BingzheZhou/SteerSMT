#ifndef CVC5_THEORY_ARITH_NL_NIA_REPAIR_FIXED_COORDINATES_H
#define CVC5_THEORY_ARITH_NL_NIA_REPAIR_FIXED_COORDINATES_H

#include "theory/arith/nl/nia_model_repair_telemetry.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>

namespace cvc5::internal::theory::arith::nl::niaRepair::coordinates {

inline constexpr std::size_t CohortSize = 64;
inline constexpr std::size_t ScanLimit = 8192;
inline constexpr uint64_t Warmup = 5 * Second;

enum class Relevance : uint8_t { Unfiltered, Filtered, InterleaveFiltered };
enum class Status : uint8_t { Observed, UnknownScope, WaitingForSeed, ScanLimit, Inconsistent };

inline bool requested() noexcept
{
  static const bool value = exact(std::getenv("CVC5_STEER_NIA_REPAIR_FIXED_COORDINATES"), "1");
  return value;
}

struct Scope
{
  Identity worker;
  const void* extension = nullptr;
  const void* manager = nullptr;
  Relevance relevance = Relevance::Unfiltered;
  bool assertBounds = false;

  bool valid() const noexcept
  {
    return worker.supportsScope() && extension && manager;
  }

  bool matches(const Scope& other) const noexcept
  {
    return worker.sameWorkerStage(other.worker) && extension == other.extension
           && manager == other.manager && relevance == other.relevance
           && assertBounds == other.assertBounds;
  }
};

template <std::size_t N>
struct Comparison
{
  bool available = false;
  std::size_t support = 0;
  std::array<uint64_t, N> elapsed{};
  std::array<std::size_t, N> unsatisfied{};
};

struct Sample
{
  uint64_t at = 0;
  uint64_t scope = 0;
  uint64_t seedAt = 0;
  Status status = Status::UnknownScope;
  std::size_t active = 0;
  std::size_t unsatisfied = 0;
  std::size_t anchorsPresent = 0;
  std::size_t anchorsUnsatisfied = 0;
  Comparison<2> pair;
  Comparison<3> triple;
};

inline uint64_t rank(uint64_t token) noexcept
{
  uint64_t x = token + 0x9e3779b97f4a7c15ULL;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
  return x ^ (x >> 31);
}

class Probe
{
 public:
  template <class ListId, class FalseId>
  Sample sample(const Scope& scope, uint64_t round, uint64_t now,
                std::size_t active, std::size_t unsatisfied,
                ListId activeId, FalseId falseId) noexcept
  {
    const Identity& worker = scope.worker;
    if (!worker.pid || !worker.start || !round || now < worker.start
        || now - worker.start >= Budget)
    {
      clearHistory();
      return {};
    }
    if (worker.pid != d_scope.worker.pid || worker.start != d_scope.worker.start)
    {
      *this = Probe{};
    }
    if (now <= d_seenAt)
    {
      clearHistory();
      return {};
    }
    d_seenAt = now;
    if (!scope.matches(d_scope) || round <= d_round)
    {
      ++d_scopeOrdinal;
      d_seedAt = 0;
      clearHistory();
    }
    d_scope = scope;
    d_round = round;

    const uint64_t elapsed = now - worker.start;
    const uint64_t bin = elapsed / Interval;
    if (elapsed < Warmup || bin <= d_emittedBin) return {};
    d_emittedBin = bin;

    Sample out;
    out.at = now;
    out.scope = scope.valid() ? d_scopeOrdinal : 0;
    out.seedAt = d_seedAt;
    out.active = active;
    out.unsatisfied = unsatisfied;
    if (!scope.valid())
    {
      clearHistory();
      return out;
    }
    if (active > ScanLimit || unsatisfied > ScanLimit || unsatisfied > active)
    {
      clearHistory();
      out.status = Status::ScanLimit;
      return out;
    }
    const bool newSeed = !d_seedAt;
    if (newSeed)
    {
      if (active < CohortSize)
      {
        out.status = Status::WaitingForSeed;
        return out;
      }
      if (!seed(active, activeId))
      {
        out.status = Status::Inconsistent;
        return out;
      }
      d_seedAt = out.seedAt = now;
    }

    Window frame;
    frame.bin = bin;
    frame.elapsed = elapsed;
    if (newSeed) frame.present.set();
    else frame.present = membership(active, activeId);
    frame.unsatisfied = membership(unsatisfied, falseId);
    if ((frame.unsatisfied & ~frame.present).any())
    {
      clearHistory();
      out.status = Status::Inconsistent;
      return out;
    }
    out.status = Status::Observed;
    out.anchorsPresent = frame.present.count();
    out.anchorsUnsatisfied = frame.unsatisfied.count();

    if (d_used && d_recent[0].bin + 1 != bin) clearHistory();
    if (d_used)
    {
      const auto& prior = d_recent[0];
      out.pair = compare(std::array<const Window*, 2>{&prior, &frame});
      if (d_used == d_recent.size())
      {
        out.triple = compare(std::array<const Window*, 3>{&d_recent[1], &prior, &frame});
      }
      d_recent[1] = prior;
    }
    d_recent[0] = frame;
    if (d_used < d_recent.size()) ++d_used;
    return out;
  }

  void discardContinuity() noexcept { clearHistory(); }

 private:
  using Members = std::bitset<CohortSize>;

  struct Ranked
  {
    uint64_t rank;
    uint64_t token;

    bool operator<(const Ranked& other) const noexcept
    {
      return rank < other.rank || (rank == other.rank && token < other.token);
    }
  };

  struct Window
  {
    uint64_t bin = 0;
    uint64_t elapsed = 0;
    Members present;
    Members unsatisfied;
  };

  void clearHistory() noexcept { d_used = 0; }

  template <class NodeId>
  bool seed(std::size_t active, NodeId nodeId) noexcept
  {
    std::array<Ranked, CohortSize> smallest;
    for (std::size_t i = 0; i < smallest.size(); ++i)
    {
      const uint64_t token = nodeId(i);
      smallest[i] = {rank(token), token};
    }
    std::make_heap(smallest.begin(), smallest.end());
    for (std::size_t i = smallest.size(); i < active; ++i)
    {
      const uint64_t token = nodeId(i);
      const Ranked candidate{rank(token), token};
      if (candidate < smallest.front())
      {
        std::pop_heap(smallest.begin(), smallest.end());
        smallest.back() = candidate;
        std::push_heap(smallest.begin(), smallest.end());
      }
    }
    for (std::size_t i = 0; i < smallest.size(); ++i) d_ids[i] = smallest[i].token;
    std::sort(d_ids.begin(), d_ids.end());
    return d_ids.front() && std::adjacent_find(d_ids.begin(), d_ids.end()) == d_ids.end();
  }

  template <class NodeId>
  Members membership(std::size_t count, NodeId nodeId) const noexcept
  {
    Members result;
    for (std::size_t i = 0; i < count; ++i)
    {
      const uint64_t token = nodeId(i);
      const auto found = std::lower_bound(d_ids.begin(), d_ids.end(), token);
      if (found != d_ids.end() && *found == token)
      {
        result.set(static_cast<std::size_t>(found - d_ids.begin()));
      }
    }
    return result;
  }

  template <std::size_t N>
  static Comparison<N> compare(const std::array<const Window*, N>& frames) noexcept
  {
    Members common = frames[0]->present;
    for (std::size_t i = 1; i < N; ++i) common &= frames[i]->present;

    Comparison<N> out;
    out.available = true;
    out.support = common.count();
    for (std::size_t i = 0; i < N; ++i)
    {
      out.elapsed[i] = frames[i]->elapsed;
      out.unsatisfied[i] = (frames[i]->unsatisfied & common).count();
    }
    return out;
  }

  Scope d_scope;
  uint64_t d_round = 0;
  uint64_t d_seenAt = 0;
  uint64_t d_emittedBin = 0;
  uint64_t d_scopeOrdinal = 0;
  uint64_t d_seedAt = 0;
  std::size_t d_used = 0;
  std::array<uint64_t, CohortSize> d_ids{};
  std::array<Window, 2> d_recent{};
};

inline Probe& state() noexcept
{
  static thread_local Probe value;
  return value;
}

}  // namespace cvc5::internal::theory::arith::nl::niaRepair::coordinates

#endif
