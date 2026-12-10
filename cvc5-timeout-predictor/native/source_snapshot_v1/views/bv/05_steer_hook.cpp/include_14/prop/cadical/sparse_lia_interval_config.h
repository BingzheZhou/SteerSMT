#ifndef STEERSMT_SPARSE_LIA_INTERVAL_CONFIG_V22_H
#define STEERSMT_SPARSE_LIA_INTERVAL_CONFIG_V22_H

// CPP-only setting. No native/public class stores this object or changes layout.
#include <cstdint>
#include <cstdlib>

namespace steersmt::liainterval {
struct Settings {
  uint64_t max_interval_conflict_delta;
  bool valid;
  bool environment_override;
};
inline constexpr const char* parameterName() noexcept {
  return "CVC5_STEER_SPARSE_LIA_MAX_CONFLICT_DELTA";
}
template <typename Getter>
inline Settings load(Getter get) noexcept {
  Settings out{1, true, false};
  const char* raw = get(parameterName());
  if (!raw) return out;
  out.environment_override = true;
  // Exactly one ASCII digit1..4. No signs/space/leading-zero/overflow conversion.
  if (raw[0] < '1' || raw[0] > '4' || raw[1] != '\0') {
    out.valid = false;
    return out;
  }
  out.max_interval_conflict_delta = static_cast<uint64_t>(raw[0] - '0');
  return out;
}
inline const Settings& settings() noexcept {
  // initialize() first returns for ordinary OFF, before calling this function.
  static const Settings value = load([](const char* key) { return std::getenv(key); });
  return value;
}
}  // namespace steersmt::liainterval
#endif
