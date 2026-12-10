#ifndef STEERSMT_PHASE_HISTORY_H
#define STEERSMT_PHASE_HISTORY_H

// Optional, independent lifecycle journal. This header has no cvc5 hooks and
// never touches the existing native13 publication ring, model, latch or gate.
// Call initialize before forking, from one thread. Disabled initialization
// performs no mmap. Callbacks supply their existing clocks; no clock is read.
//
// Snapshot semantics: one coherent, already committed shared-event prefix,
// filtered by query_start <= callback_ns <= now. This is not the byte-arrival
// order of stderr. Sequence orders each PID, while callback clocks may reverse.
// No entry, invalidation or missing process is an assertion of worker liveness.
// No overwrite is allowed: capacity/identity/reentrancy faults make extras
// missing, never estimated. No solver, terminal, credentials or I/O is used.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>
#include <optional>
#include <sys/mman.h>
#include <unistd.h>

namespace steersmt::phasehistory {

constexpr uint64_t Second = 1000000000ULL;
constexpr size_t FeatureCount = 9;
constexpr size_t MaxWriters = 64;
constexpr size_t MaxEvents = 4096;
constexpr const char* Schema = "native_phase_history_committed_prefix_v1";
constexpr const char* Environment = "CVC5_STEER_PHASE_HISTORY";
constexpr std::array<const char*, FeatureCount> FeatureNames{{
    "frontend_entry_count", "frontend_entry_distinct_process_count",
    "frontend_entry_last5s", "frontend_entry_last20s",
    "frontend_entry_most_recent_age_s", "frontend_entry_finite_fraction",
    "frontend_entry_distinct_frontend_count", "native_stage_entry_count",
    "native_stage_entry_most_recent_age_s"}};

enum class Frontend : uint64_t { Unknown = 0, Mini = 1, Cadical = 2, EagerBv = 3 };
enum class StageKind : uint64_t { Unknown = 0, Finite = 1, Unbounded = 2 };
enum class State : uint64_t { Disabled = 0, Ready = 1, Unknown = 2 };
enum class Fault : uint64_t {
  None = 0, Configuration = 1, Identity = 2, Reentrant = 4,
  WriterCapacity = 8, EventCapacity = 16, Sequence = 32
};

struct Snapshot {
  bool complete = false;
  State state = State::Unknown;
  std::array<std::optional<double>, FeatureCount> extras{};
  uint64_t committed_prefix = 0;
  uint64_t included_events = 0;
  uint64_t fault_bits = 0;
};

namespace detail {
constexpr size_t Words = 8;
enum class Kind : uint64_t { Enter = 1, Stage = 2 };
struct Event {
  std::atomic<uint64_t> commit{0};
  std::array<std::atomic<uint64_t>, Words> words{};
};
struct Writer {
  std::atomic<uint64_t> pid{0}, busy{0}, last_sequence{0};
};
struct Shared {
  uint64_t query_start = 0;
  std::atomic<uint64_t> fault{0}, reserved{0}, committed{0};
  std::array<Writer, MaxWriters> writers{};
  std::array<Event, MaxEvents> events{};
};
static_assert(std::atomic<uint64_t>::is_always_lock_free,
              "fork-shared journal requires lock-free uint64 atomics");
}  // namespace detail

struct JournalTestAccess;
class Journal {
 public:
  Journal() noexcept = default;
  Journal(const Journal&) = delete;
  Journal& operator=(const Journal&) = delete;
  ~Journal() noexcept { if (shared_) (void)::munmap(shared_, sizeof(detail::Shared)); }

  bool initialize(uint64_t query_start, bool enabled = false) noexcept {
    if (shared_) {
      if (enabled && query_start == shared_->query_start) return true;
      fault(Fault::Configuration); return false;
    }
    if (!enabled) { initialization_ = State::Disabled; return false; }
    initialization_ = State::Unknown;
    if (!query_start) return false;
    void* memory = ::mmap(nullptr, sizeof(detail::Shared), PROT_READ | PROT_WRITE,
                          MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) return false;
    shared_ = new(memory) detail::Shared;
    shared_->query_start = query_start;
    initialization_ = State::Ready;
    return true;
  }

  bool initializeFromEnv(uint64_t query_start, const char* name = Environment) noexcept {
    const char* flag = name ? std::getenv(name) : nullptr;
    if (!flag || !*flag || !std::strcmp(flag, "0")) return initialize(query_start, false);
    if (std::strcmp(flag, "1")) { initialization_ = State::Unknown; fault(Fault::Configuration); return false; }
    return initialize(query_start, true);
  }

  bool enter(uint64_t pid, uint64_t query_start, uint64_t context,
             uint64_t callback_ns, StageKind stage, Frontend frontend,
             uint64_t printed_sequence) noexcept {
    return append(detail::Kind::Enter, pid, query_start, context, callback_ns,
                  stage, frontend, printed_sequence);
  }

  bool stage_entry(uint64_t pid, uint64_t query_start, uint64_t callback_ns,
                   StageKind stage, uint64_t printed_sequence) noexcept {
    return append(detail::Kind::Stage, pid, query_start, 0, callback_ns,
                  stage, Frontend::Unknown, printed_sequence);
  }

  Snapshot snapshot(uint64_t now) const noexcept {
    Snapshot out;
    if (!shared_) { out.state = initialization_; return out; }
    if (now < shared_->query_start) return out;
    out.fault_bits = shared_->fault.load(std::memory_order_acquire);
    if (out.fault_bits) return out;
    for (const auto& writer : shared_->writers)
      if (writer.busy.load(std::memory_order_acquire)) return out;
    const uint64_t reserved = shared_->reserved.load(std::memory_order_acquire);
    const uint64_t end = shared_->committed.load(std::memory_order_acquire);
    out.committed_prefix = end;
    if (end != reserved || end > MaxEvents) return out;  // No incomplete reservation.
    uint64_t entered = 0, finite = 0, last5 = 0, last20 = 0, stages = 0;
    uint64_t last_enter = 0, last_stage = 0, frontends = 0, pids = 0;
    for (uint64_t n = 0; n < end; ++n) {
      const auto& event = shared_->events[size_t(n)];
      if (event.commit.load(std::memory_order_acquire) != n + 1) return Snapshot{};
      std::array<uint64_t, detail::Words> w{};
      for (size_t k = 0; k < w.size(); ++k) w[k] = event.words[k].load(std::memory_order_relaxed);
      if (event.commit.load(std::memory_order_acquire) != n + 1) return Snapshot{};
      // kind, writer-slot, pid, query-start, context, callback, packed role, sequence.
      if (w[1] >= MaxWriters || w[3] != shared_->query_start || !w[2] || !w[5] || !w[7]
          || shared_->writers[size_t(w[1])].pid.load(std::memory_order_acquire) != w[2])
        return Snapshot{};
      if (w[5] < shared_->query_start || w[5] > now) continue;
      ++out.included_events;
      const auto kind = detail::Kind(w[0]);
      const auto stage = StageKind(w[6] & 0xff);
      const auto frontend = Frontend(w[6] >> 8);
      if (stage != StageKind::Finite && stage != StageKind::Unbounded) return Snapshot{};
      if (kind == detail::Kind::Enter) {
        if (!w[4] || frontend < Frontend::Mini || frontend > Frontend::EagerBv) return Snapshot{};
        ++entered; finite += stage == StageKind::Finite;
        pids |= uint64_t(1) << w[1];
        frontends |= uint64_t(1) << uint64_t(frontend);
        const uint64_t age = now - w[5];
        last5 += age <= 5 * Second; last20 += age <= 20 * Second;
        if (w[5] > last_enter) last_enter = w[5];
      } else if (kind == detail::Kind::Stage) {
        if (w[4] || frontend != Frontend::Unknown) return Snapshot{};
        ++stages; if (w[5] > last_stage) last_stage = w[5];
      } else return Snapshot{};
    }
    // Concurrent append/read is not turned into a partially observed vector.
    if (shared_->reserved.load(std::memory_order_acquire) != reserved
        || shared_->committed.load(std::memory_order_acquire) != end
        || shared_->fault.load(std::memory_order_acquire)) return Snapshot{};
    for (const auto& writer : shared_->writers)
      if (writer.busy.load(std::memory_order_acquire)) return Snapshot{};
    out.extras[0] = double(entered);
    out.extras[1] = double(bits(pids));
    out.extras[2] = double(last5); out.extras[3] = double(last20);
    if (entered) { out.extras[4] = double(now - last_enter) / double(Second);
                   out.extras[5] = double(finite) / double(entered); }
    out.extras[6] = double(bits(frontends)); out.extras[7] = double(stages);
    if (stages) out.extras[8] = double(now - last_stage) / double(Second);
    out.complete = true; out.state = State::Ready;
    return out;
  }

  bool enabled() const noexcept { return shared_ != nullptr; }
  static constexpr size_t sharedBytes() noexcept { return sizeof(detail::Shared); }

 private:
  friend struct JournalTestAccess;  // Standalone synthetic fault fixtures only.
  detail::Shared* shared_ = nullptr;
  State initialization_ = State::Disabled;

  static unsigned bits(uint64_t value) noexcept {
    unsigned count = 0; while (value) { value &= value - 1; ++count; } return count;
  }
  void fault(Fault why) noexcept {
    if (shared_) shared_->fault.fetch_or(uint64_t(why), std::memory_order_release);
  }
  detail::Writer* writer(uint64_t pid, size_t& index) noexcept {
    for (size_t i = 0; i < MaxWriters; ++i) {
      auto& slot = shared_->writers[i];
      uint64_t actual = slot.pid.load(std::memory_order_acquire);
      if (actual == pid) { index = i; return &slot; }
      if (!actual && slot.pid.compare_exchange_strong(actual, pid, std::memory_order_acq_rel)) {
        index = i; return &slot;
      }
      if (actual == pid) { index = i; return &slot; }
    }
    fault(Fault::WriterCapacity); return nullptr;
  }
  void advance() noexcept {
    for (size_t tries = 0; tries < MaxEvents; ++tries) {
      uint64_t next = shared_->committed.load(std::memory_order_acquire);
      if (next >= MaxEvents || next >= shared_->reserved.load(std::memory_order_acquire)
          || shared_->events[size_t(next)].commit.load(std::memory_order_acquire) != next + 1) return;
      (void)shared_->committed.compare_exchange_strong(next, next + 1, std::memory_order_acq_rel);
    }
  }
  bool append(detail::Kind kind, uint64_t pid, uint64_t query_start, uint64_t context,
              uint64_t timestamp, StageKind stage, Frontend frontend, uint64_t sequence) noexcept {
    if (!shared_) return false;
    if (shared_->fault.load(std::memory_order_acquire)) return false;
    if (pid != uint64_t(::getpid()) || query_start != shared_->query_start || !timestamp || !sequence
        || (stage != StageKind::Finite && stage != StageKind::Unbounded)
        || (kind == detail::Kind::Enter && (!context || frontend < Frontend::Mini || frontend > Frontend::EagerBv))) {
      fault(Fault::Identity); return false;
    }
    size_t index = 0;
    auto* slot = writer(pid, index); if (!slot) return false;
    uint64_t free = 0;
    if (!slot->busy.compare_exchange_strong(free, 1, std::memory_order_acq_rel)) {
      fault(Fault::Reentrant); return false;
    }
    struct Release { std::atomic<uint64_t>& busy; ~Release() { busy.store(0, std::memory_order_release); } } release{slot->busy};
    if (sequence <= slot->last_sequence.load(std::memory_order_acquire)) {
      fault(Fault::Sequence); return false;
    }
    slot->last_sequence.store(sequence, std::memory_order_release);
    const uint64_t n = shared_->reserved.fetch_add(1, std::memory_order_acq_rel);
    if (n >= MaxEvents) { fault(Fault::EventCapacity); return false; }
    const std::array<uint64_t, detail::Words> data{{uint64_t(kind), uint64_t(index), pid,
        query_start, context, timestamp, uint64_t(stage) | (uint64_t(frontend) << 8), sequence}};
    auto& event = shared_->events[size_t(n)];
    for (size_t k = 0; k < data.size(); ++k) event.words[k].store(data[k], std::memory_order_relaxed);
    event.commit.store(n + 1, std::memory_order_release);
    advance();
    return !shared_->fault.load(std::memory_order_acquire);
  }
};

}  // namespace steersmt::phasehistory
#endif
