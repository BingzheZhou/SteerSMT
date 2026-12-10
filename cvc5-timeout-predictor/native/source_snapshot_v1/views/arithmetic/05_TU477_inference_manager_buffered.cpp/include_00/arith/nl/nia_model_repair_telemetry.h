#ifndef CVC5_THEORY_ARITH_NL_NIA_MODEL_REPAIR_TELEMETRY_H
#define CVC5_THEORY_ARITH_NL_NIA_MODEL_REPAIR_TELEMETRY_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace cvc5::internal::theory::arith::nl::niaRepair {

inline constexpr uint64_t Second = 1000000000ULL;
inline constexpr uint64_t Interval = 5 * Second;
inline constexpr uint64_t Budget = 600 * Second;
inline constexpr std::size_t MaxAssertions = 512;
inline constexpr std::size_t MaxTags = 128;

inline bool exact(const char* value, const char* expected) noexcept
{
  return value && std::strcmp(value, expected) == 0;
}

inline bool enabled() noexcept
{
  static const bool value =
      exact(std::getenv("CVC5_STEER_NIA_MODEL_REPAIR_TELEMETRY"), "1")
      && exact(std::getenv("CVC5_STEER_INPUT_LOGIC"), "QF_NIA")
      && exact(std::getenv("CVC5_LLM_ENABLE"), "0")
      && exact(std::getenv("CVC5_STEER_MODE"), "shadow")
      && exact(std::getenv("CVC5_STEER_TIMEOUT_RISK"), "experimental_phase_collect");
  return value;
}

enum class Stage : uint8_t { Missing, Finite, Unbounded };

struct Identity
{
  uint64_t pid = 0;
  uint64_t start = 0;
  uint64_t frontendGeneration = 0;
  int64_t strategy = -1;
  Stage stage = Stage::Missing;

  bool sameWorkerStage(const Identity& other) const noexcept
  {
    return pid == other.pid && start == other.start
           && frontendGeneration == other.frontendGeneration
           && strategy == other.strategy && stage == other.stage;
  }

  bool supportsScope() const noexcept
  {
    return frontendGeneration != 0 && stage != Stage::Missing;
  }
};

struct Sample
{
  uint64_t scope = 0;
  uint64_t at = 0;
  std::size_t active = 0;
  std::size_t violated = 0;
  uint64_t priorAt = 0;
  std::size_t priorViolated = 0;
  uint64_t accepted = 0;
  bool acceptedSaturated = false;
};

class Buffer
{
 public:
  template <class NodeId>
  Sample begin(const Identity& id, const void* extension, const void* manager,
               uint64_t round, uint64_t now, std::size_t active,
               std::size_t violated, NodeId nodeId) noexcept
  {
    d_active = false;
    if (id.pid == 0 || id.start == 0 || now < id.start
        || now - id.start >= Budget || violated > active)
    {
      d_valid = false;
      d_priorAt = 0;
      dropTags();
      return {};
    }
    if (id.pid != d_id.pid || id.start != d_id.start)
    {
      *this = Buffer{};
    }
    const bool valid = id.supportsScope() && extension && manager && round
                       && active != 0 && active <= MaxAssertions;
    bool same = valid && d_valid && id.sameWorkerStage(d_id)
                && extension == d_extension && manager == d_manager
                && round > d_round && now > d_lastRoundAt && active == d_activeCount;
    for (std::size_t i = 0; same && i < active; ++i)
    {
      same = d_assertions[i] == nodeId(i);
    }
    if (!same)
    {
      if (valid)
      {
        ++d_scope;
        for (std::size_t i = 0; i < active; ++i) d_assertions[i] = nodeId(i);
      }
      d_priorAt = 0;
      d_accepted = 0;
      d_saturated = false;
      dropTags();
    }
    d_id = id;
    d_extension = extension;
    d_manager = manager;
    d_round = round;
    d_lastRoundAt = now;
    d_activeCount = active;
    d_active = d_valid = valid;

    const uint64_t bin = (now - id.start) / Interval;
    if (d_emitted && bin <= d_emittedBin) return {};
    d_emitted = true;
    d_emittedBin = bin;
    const Sample sample{valid ? d_scope : 0, now, active, violated,
                        d_priorAt, d_priorViolated, d_accepted, d_saturated};
    d_priorAt = valid ? now : 0;
    d_priorViolated = violated;
    d_accepted = 0;
    return sample;
  }

  void finish() noexcept { d_active = false; }

  void forget(const void* manager, const void* lemma) noexcept
  {
    if (d_tagCount == 0 || manager != d_manager) return;
    for (auto& tag : d_tags)
    {
      if (tag.lemma == lemma)
      {
        tag = {};
        --d_tagCount;
        return;
      }
    }
  }

  void queued(const void* manager, const void* lemma, uint32_t inference,
              uint64_t node) noexcept
  {
    if (!d_active || manager != d_manager || !lemma || !node) return;
    for (auto& tag : d_tags)
    {
      if (!tag.lemma)
      {
        tag = {lemma, inference, node};
        ++d_tagCount;
        return;
      }
    }
    d_saturated = true;
  }

  bool take(const void* manager, const void* lemma, uint32_t inference,
            uint64_t node) noexcept
  {
    if (d_tagCount == 0 || manager != d_manager) return false;
    for (auto& tag : d_tags)
    {
      if (tag.lemma == lemma)
      {
        const bool same = tag.inference == inference && tag.node == node;
        tag = {};
        --d_tagCount;
        if (!same) d_saturated = true;
        return same;
      }
    }
    return false;
  }

  void accepted(const Identity& id, uint64_t now) noexcept
  {
    if (d_valid && id.sameWorkerStage(d_id) && now > d_lastRoundAt
        && now - id.start < Budget)
    {
      ++d_accepted;
    }
    else
    {
      // A queued lemma can cross a stage transition. There is no same-scope
      // acceptance for it and the next interval cannot be treated as complete.
      d_saturated = true;
    }
  }

  void unavailableAcceptance() noexcept { d_saturated = true; }

 private:
  struct Tag
  {
    const void* lemma = nullptr;
    uint32_t inference = 0;
    uint64_t node = 0;
  };

  void dropTags() noexcept
  {
    d_tags = {};
    d_tagCount = 0;
  }

  Identity d_id;
  const void* d_extension = nullptr;
  const void* d_manager = nullptr;
  uint64_t d_round = 0;
  uint64_t d_lastRoundAt = 0;
  uint64_t d_scope = 0;
  uint64_t d_emittedBin = 0;
  uint64_t d_priorAt = 0;
  uint64_t d_accepted = 0;
  std::size_t d_activeCount = 0;
  std::size_t d_tagCount = 0;
  std::size_t d_priorViolated = 0;
  bool d_active = false;
  bool d_valid = false;
  bool d_emitted = false;
  bool d_saturated = false;
  std::array<uint64_t, MaxAssertions> d_assertions{};
  std::array<Tag, MaxTags> d_tags{};
};

inline Buffer& state() noexcept
{
  static thread_local Buffer value;
  return value;
}

// Resolve actual native stage/time only after an original tagged lemma is sent.
void observeAcceptance() noexcept;

struct Round
{
  ~Round() { if (active) state().finish(); }
  bool active = false;
};

}  // namespace cvc5::internal::theory::arith::nl::niaRepair

#endif
