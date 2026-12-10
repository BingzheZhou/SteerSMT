#ifndef STEERSMT_PHASE_PUBLISHER_H
#define STEERSMT_PHASE_PUBLISHER_H

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>

namespace steersmt::riskphase {

constexpr uint64_t PublisherSecond = 1000000000ULL;
constexpr size_t PublisherFeatureCount = 5;

enum class PublisherFront : uint8_t { Unknown, Mini, Cadical, EagerBv };
enum class PublisherStage : uint8_t { Unknown, Finite, Unbounded };

struct PublisherIdentity {
  uint64_t pid = 0;
  uint64_t context = 0;
  uint64_t epoch = 0;
  uint64_t generation = 0;
  uint64_t query_start_ns = 0;
  PublisherFront frontend = PublisherFront::Unknown;
  PublisherStage stage = PublisherStage::Unknown;
};

inline PublisherFront publisherFront(const char* name) noexcept {
  if (!name) return PublisherFront::Unknown;
  if (std::strcmp(name, "minisat_cdclt") == 0) return PublisherFront::Mini;
  if (std::strcmp(name, "cadical_cdclt") == 0) return PublisherFront::Cadical;
  if (std::strcmp(name, "eager_bv") == 0) return PublisherFront::EagerBv;
  return PublisherFront::Unknown;
}

inline PublisherStage publisherStage(const char* name) noexcept {
  if (!name) return PublisherStage::Unknown;
  if (std::strcmp(name, "finite") == 0) return PublisherStage::Finite;
  if (std::strcmp(name, "unbounded") == 0) return PublisherStage::Unbounded;
  return PublisherStage::Unknown;
}

// Resolve the writer-supplied alias only for the same eager callback identity.
// The native context remains the solver pointer in the original sample.
inline uint64_t eagerPublisherContext(const PublisherIdentity& sample,
                                      const PublisherIdentity& entered,
                                      uint64_t issuing_pid,
                                      uint64_t frontend_context,
                                      uint64_t native_context) noexcept {
  if (!issuing_pid || sample.pid != issuing_pid || entered.pid != issuing_pid
      || !frontend_context || !native_context || sample.context != native_context
      || entered.context != frontend_context || !sample.epoch || sample.epoch != entered.epoch
      || !sample.generation || sample.generation != entered.generation
      || !sample.query_start_ns || sample.query_start_ns != entered.query_start_ns
      || sample.frontend != PublisherFront::EagerBv || entered.frontend != PublisherFront::EagerBv
      || sample.stage != entered.stage
      || (sample.stage != PublisherStage::Finite && sample.stage != PublisherStage::Unbounded)) {
    return 0;
  }
  return frontend_context;
}

struct PublisherVector {
  bool complete = false;
  std::array<std::optional<double>, PublisherFeatureCount> values{};
};

// Only the callback thread that saw entry may supply phase features. A child
// inherits TLS bytes on fork, but a different PID can never use that record.
// The process identity is used for checking and is not a model input.
class PublisherRecord {
 public:
  void invalidate() noexcept { valid_ = false; }

  void enter(const PublisherIdentity& identity, uint64_t callback_ns) noexcept {
    invalidate();
    const bool known_front = identity.frontend == PublisherFront::Mini
                             || identity.frontend == PublisherFront::Cadical
                             || identity.frontend == PublisherFront::EagerBv;
    const bool known_stage = identity.stage == PublisherStage::Finite
                             || identity.stage == PublisherStage::Unbounded;
    if (identity.pid == 0 || identity.context == 0 || identity.generation == 0
        || identity.query_start_ns == 0 || callback_ns < identity.query_start_ns
        || !known_front || !known_stage) {
      return;
    }
    identity_ = identity;
    callback_ns_ = callback_ns;
    valid_ = true;
  }

  PublisherVector at(const PublisherIdentity& current, uint64_t capture_ns) const noexcept {
    PublisherVector result;
    if (!valid_ || !matches(current) || capture_ns < callback_ns_
        || capture_ns - current.query_start_ns >= 600 * PublisherSecond) {
      return result;
    }
    result.complete = true;
    result.values = {
        double(current.stage == PublisherStage::Finite),
        double(current.frontend == PublisherFront::Mini),
        double(current.frontend == PublisherFront::Cadical),
        double(current.frontend == PublisherFront::EagerBv),
        double(capture_ns - callback_ns_) / double(PublisherSecond),
    };
    return result;
  }

 private:
  bool matches(const PublisherIdentity& current) const noexcept {
    return identity_.pid == current.pid && identity_.context == current.context
           && identity_.epoch == current.epoch && identity_.generation == current.generation
           && identity_.query_start_ns == current.query_start_ns
           && identity_.frontend == current.frontend && identity_.stage == current.stage;
  }

  PublisherIdentity identity_{};
  uint64_t callback_ns_ = 0;
  bool valid_ = false;
};

inline PublisherRecord& publisherRecord() noexcept {
  static thread_local PublisherRecord local;
  return local;
}

}  // namespace steersmt::riskphase

#endif
