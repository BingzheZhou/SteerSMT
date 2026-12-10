// Opt-in observation for baseline timeout prediction. No gate or solver writes.
#ifndef STEERSMT_TIMEOUT_PREDICTION_PROBE_V1_H
#define STEERSMT_TIMEOUT_PREDICTION_PROBE_V1_H

#include "prop/cadical/bounded_stage_telemetry.h"
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <time.h>

namespace steersmt::timeoutprobe {

struct Settings {
  bool valid = true;
  bool enabled = false;
};

template<class Getter> Settings loadSettings(Getter get) {
  Settings out;
  const char* mode = get("CVC5_STEER_MODE");
  const char* enable = get("CVC5_LLM_ENABLE");
  // Ordinary OFF does not consume the new option.
  if ((!mode || std::strcmp(mode, "shadow"))
      && (!enable || std::strcmp(enable, "1"))) return out;
  const char* value = get("CVC5_STEER_TIMEOUT_PREDICTION_PROBE");
  if (!value || !std::strcmp(value, "0")) return out;
  if (std::strcmp(value, "1") || !mode || std::strcmp(mode, "shadow")) {
    out.valid = false;
    return out;
  }
  out.enabled = true;
  return out;
}

inline const Settings& settings() {
  static const Settings value = loadSettings(
      [](const char* key) { return std::getenv(key); });
  return value;
}

struct Identity {
  uint64_t pid = 0, context = 0, epoch = 0, generation = 0;
  bool operator==(const Identity& other) const noexcept {
    return pid == other.pid && context == other.context
        && epoch == other.epoch && generation == other.generation;
  }
};

// This state belongs to an observer, never a native solver or shared CAS.
// Actual callbacks are not interpolated to nominal sample times.
struct Cadence {
  Identity identity;
  uint64_t last_ns = 0, sequence = 0;
  bool initialized = false;
  bool due(const Identity& next, uint64_t now_ns, bool terminal = false) noexcept {
    if (!initialized || !(identity == next)) {
      identity = next; initialized = true; last_ns = now_ns; sequence = 1;
      return true;
    }
    if (now_ns < last_ns) return false;
    if (!terminal && now_ns - last_ns < 1000000000ULL) return false;
    last_ns = now_ns; ++sequence;
    return true;
  }
};

struct Sample {
  Identity identity;
  uint64_t monotonic_ns = 0, query_start_ns = 0, sequence = 0;
  const char* frontend = "unknown";
  const char* native_logic = "unknown";
  const char* input_logic = "unknown";
  const char* native_point = "unknown";
  const char* stage_kind = "unknown";
  int64_t strategy_id = -1;
  bool terminal = false, native_available = false, safe_point = false;
  std::optional<bool> native_in_search, native_in_conflict, native_cdcl_phase;
  std::optional<uint64_t> conflicts, decisions, propagations, restarts;
  std::optional<uint64_t> native_vars, native_trail_size, native_decision_level;
  std::optional<double> stage_remaining_s;
  double global_remaining_s = 0, effective_remaining_s = 0;
};

inline bool emit(int fd, const Sample& value) noexcept {
  namespace b = cvc5::internal::prop::steer::boundedstage;
  b::ScopedEnvironment environment;
  if (value.monotonic_ns < value.query_start_ns) return false;
  b::Writer<3072> out;
  const auto nullableNumber = [&](const char* key, const auto& number) {
    out.literal(",").quoted(key).literal(":");
    if (number) out.unsignedInteger(*number); else out.literal("null");
  };
  const auto nullableBool = [&](const char* key, const std::optional<bool>& flag) {
    out.literal(",").quoted(key).literal(":");
    if (!flag) out.literal("null");
    else if (*flag) out.literal("true"); else out.literal("false");
  };
  out.literal("[steersmt-timeout-probe] {\"schema_version\":\"query_timeout_probe_v1\",\"mode\":\"shadow\",\"api_calls\":0,\"observer_only\":true,\"gate_evaluated\":false,\"pid\":")
      .unsignedInteger(value.identity.pid).literal(",\"context\":").unsignedInteger(value.identity.context)
      .literal(",\"epoch\":").unsignedInteger(value.identity.epoch)
      .literal(",\"identity_generation\":").unsignedInteger(value.identity.generation)
      .literal(",\"sample_sequence\":").unsignedInteger(value.sequence)
      .literal(",\"monotonic_ns\":").unsignedInteger(value.monotonic_ns)
      .literal(",\"query_start_ns\":").unsignedInteger(value.query_start_ns)
      .literal(",\"query_elapsed_ns\":").unsignedInteger(value.monotonic_ns-value.query_start_ns)
      .literal(",\"frontend\":").quoted(value.frontend)
      .literal(",\"native_logic\":").quoted(value.native_logic)
      .literal(",\"input_logic_metadata\":").quoted(value.input_logic)
      .literal(",\"native_point\":").quoted(value.native_point)
      .literal(",\"terminal\":").bytes(value.terminal ? "true" : "false",value.terminal ? 4 : 5)
      .literal(",\"native_available\":").bytes(value.native_available ? "true" : "false",value.native_available ? 4 : 5)
      .literal(",\"safe_point\":").bytes(value.safe_point ? "true" : "false",value.safe_point ? 4 : 5)
      .literal(",\"strategy_id\":");
  if(value.strategy_id < 0) out.literal("null"); else out.integer(value.strategy_id);
  out.literal(",\"stage_budget_kind\":").quoted(value.stage_kind)
      .literal(",\"global_remaining_s\":").real(value.global_remaining_s)
      .literal(",\"effective_remaining_s\":").real(value.effective_remaining_s)
      .literal(",\"stage_remaining_s\":");
  if(value.stage_remaining_s) out.real(*value.stage_remaining_s); else out.literal("null");
  // Only real observations are exported. Mapping and trail scans are omitted.
  nullableNumber("conflicts",value.conflicts);
  nullableNumber("decisions",value.decisions);
  nullableNumber("propagations",value.propagations);
  nullableNumber("restarts",value.restarts);
  nullableNumber("native_vars",value.native_vars);
  nullableNumber("native_trail_size",value.native_trail_size);
  nullableNumber("native_decision_level",value.native_decision_level);
  nullableBool("native_in_search",value.native_in_search);
  nullableBool("native_in_conflict",value.native_in_conflict);
  nullableBool("native_cdcl_phase",value.native_cdcl_phase);
  timespec cpu{};
  std::optional<uint64_t> cpu_ns;
  if (!clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&cpu) && cpu.tv_sec >= 0
      && uint64_t(cpu.tv_sec) <= (UINT64_MAX-uint64_t(cpu.tv_nsec))/1000000000ULL)
    cpu_ns = uint64_t(cpu.tv_sec)*1000000000ULL+uint64_t(cpu.tv_nsec);
  nullableNumber("process_cpu_ns",cpu_ns);
  out.literal(",\"usable_atoms\":null,\"observed_trail_hash\":null,\"mapping_scanned\":false,\"trail_scanned\":false,\"nominal_period_ns\":1000000000}");
  return out.writeLine(fd);
}

} // namespace steersmt::timeoutprobe
#endif
