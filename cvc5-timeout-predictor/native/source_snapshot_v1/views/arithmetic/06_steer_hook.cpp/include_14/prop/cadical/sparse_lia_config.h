#ifndef STEERSMT_SPARSE_LIA_CONFIG_V11_H
#define STEERSMT_SPARSE_LIA_CONFIG_V11_H

#include "sparse_lia_gate.h"
#include <functional>
#include <sstream>

namespace steersmt {

struct SparseLiaSettings {
  SparseLiaConfig config;
  bool valid = true;
  bool environment_override = false;
  std::string error_key;
};

// ASCII decimal only. Bound checks occur before multiplication/addition, so
// oversized strings cannot wrap into a plausible threshold. No "unlimited".
inline bool sparseLiaBoundedUnsigned(const char* raw, uint64_t minimum,
                                     uint64_t maximum, uint64_t& target) {
  if (!raw || !*raw) return false;
  uint64_t value = 0;
  for (const char* p = raw; *p; ++p) {
    if (*p < '0' || *p > '9') return false;
    const uint64_t digit = static_cast<uint64_t>(*p - '0');
    if (value > maximum / 10
        || (value == maximum / 10 && digit > maximum % 10)) return false;
    value = value * 10 + digit;
  }
  if (value < minimum) return false;
  target = value;
  return true;
}

inline SparseLiaSettings loadSparseLiaSettings(
    const std::function<const char*(const char*)>& get) {
  SparseLiaSettings out;
  const auto number = [&](const char* key, uint64_t minimum, uint64_t maximum,
                          uint64_t& target) {
    if (!out.valid) return;
    const char* raw = get(key);
    if (!raw) return;
    out.environment_override = true;
    if (!sparseLiaBoundedUnsigned(raw, minimum, maximum, target)) {
      out.valid = false;
      out.error_key = key;
    }
  };
  number("CVC5_STEER_SPARSE_LIA_CONFLICT_CAP", 1, 200,
         out.config.max_total_conflicts_exclusive);
  number("CVC5_STEER_SPARSE_LIA_MAX_DECISION_DELTA", 0, 32,
         out.config.max_interval_decision_delta);
  return out;
}

inline std::string sparseLiaSettingsJson(const SparseLiaSettings& s,
                                       const std::string& inputLogic,
                                       bool legacyConfigValid,
                                       uint64_t maxIntervalConflicts = 1) {
  std::ostringstream out;
  out << "{\"schema_version\":\"sparse_lia_aggregate_v2\","
      << "\"parameter_schema_version\":\"sparse_lia_parameters_v1\","
      << "\"valid\":" << (s.valid ? "true" : "false")
      << ",\"configuration_status\":\""
      << (s.environment_override ? "EXPLICIT_ENVIRONMENT" : "DEFAULT") << '"'
      << ",\"error_key\":\"" << s.error_key << '"'
      << ",\"input_logic\":\"" << inputLogic << '"'
      << ",\"enabled\":"
      << (s.valid && legacyConfigValid && inputLogic == "QF_LIA" ? "true" : "false")
      << ",\"frontend\":\"cdclt\","
         "\"frontends\":[\"cadical_cdclt\",\"minisat_cdclt\"],"
         "\"minisat_sparse_connected\":true,\"requires_native_logic\":\"QF_LIA\","
         "\"warmup_s\":120,\"max_total_conflicts_exclusive\":"
      << s.config.max_total_conflicts_exclusive
      << ",\"intervals\":2,\"min_interval_cpu_s\":10,\"min_interval_wall_s\":10,"
         "\"max_interval_conflict_delta\":" << maxIntervalConflicts
      << ",\"max_interval_decision_delta\":"
      << s.config.max_interval_decision_delta
      << ",\"min_effective_remaining_s\":90,"
         "\"history_scope\":\"one_current_identity_per_process\","
         "\"shared_one_shot_claim\":true,"
         "\"history_policy\":\"safe_anchors_preserve_valid_unsafe_v1\","
         "\"source_release\":\"v11_sparse_params_20261110\","
         "\"parameter_bounds\":{\"max_total_conflicts_exclusive\":[1,200],"
         "\"max_interval_decision_delta\":[0,32]}}";
  return out.str();
}
}  // namespace steersmt
#endif
