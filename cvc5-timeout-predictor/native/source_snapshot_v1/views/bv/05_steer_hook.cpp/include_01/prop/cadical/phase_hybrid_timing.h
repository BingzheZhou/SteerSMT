#ifndef STEERSMT_PHASE_HYBRID_TIMING_H
#define STEERSMT_PHASE_HYBRID_TIMING_H

#include <atomic>
#include <cstdint>

namespace steersmt::phasehybrid {

inline constexpr uint64_t Second = 1'000'000'000;
inline constexpr uint64_t Grace = 15 * Second;
inline constexpr uint64_t Prefix = 120 * Second;
inline constexpr uint64_t Limit = 510 * Second;

struct Settings {
  bool configured = false;
  bool valid = true;
  uint32_t scoreMin = 0;
  uint32_t fallbackMin = 0;
  uint32_t fallbackFloor = 0;
  constexpr bool enabled() const noexcept { return configured && valid; }
};

constexpr int decimalSeconds(const char* text) noexcept {
  if (!text || !*text || (*text == '0' && text[1])) return -1;
  int value = 0;
  for (unsigned i = 0; i < 3; ++i) {
    const char digit = text[i];
    if (!digit) return value;
    if (digit < '0' || digit > '9') return -1;
    value = value * 10 + digit - '0';
  }
  return text[3] ? -1 : value;
}

template <typename Landmarks>
constexpr Settings parse(bool present, bool logicMatches, const char* scoreMin,
                         const char* fallbackMin, const char* fallbackFloor,
                         const Landmarks& landmarks) noexcept {
  if (!present) return {};
  const int score = decimalSeconds(scoreMin);
  const int fallback = decimalSeconds(fallbackMin);
  const int floor = decimalSeconds(fallbackFloor);
  bool scoreKnown = false, fallbackKnown = false;
  for (const auto nominal : landmarks) {
    scoreKnown |= score > 0 && uint32_t(score) == uint32_t(nominal);
    fallbackKnown |= fallback > 0 && uint32_t(fallback) == uint32_t(nominal);
  }
  if (!logicMatches || !scoreKnown || uint64_t(score) * Second > Prefix - Grace
      || !((fallback == 0 && floor == 0)
           || (fallbackKnown && floor > int(Prefix / Second) && floor <= int(Limit / Second)))) {
    return {true, false, 0, 0, 0};
  }
  return {true, true, uint32_t(score), uint32_t(fallback), uint32_t(floor)};
}

constexpr uint64_t scoreDue(const Settings& settings, uint32_t nominal, uint64_t capture,
                            uint64_t evaluated) noexcept {
  return settings.enabled() && nominal >= settings.scoreMin && capture != 0
             && capture <= Prefix - Grace && capture <= evaluated && evaluated <= Prefix
         ? capture + Grace : 0;
}

constexpr uint64_t fallbackDue(const Settings& settings, uint64_t capture) noexcept {
  if (!settings.enabled() || !settings.fallbackMin || capture == 0 || capture > Limit - Grace) return 0;
  const uint64_t floor = uint64_t(settings.fallbackFloor) * Second;
  const uint64_t due = capture + Grace > floor ? capture + Grace : floor;
  return due > Prefix && due <= Limit ? due : 0;
}

constexpr bool fallbackCapture(const Settings& settings, uint32_t nominal, uint64_t capture,
                              uint64_t evaluated) noexcept {
  return nominal >= settings.fallbackMin && capture <= evaluated && evaluated <= Limit
         && fallbackDue(settings, capture) != 0;
}

enum class Route : uint8_t { None, Score, Fallback };
struct Decision {
  Route route = Route::None;
  uint64_t capture = 0;
  uint64_t due = 0;
  constexpr bool ready(uint64_t now) const noexcept {
    return route != Route::None && due && due <= now && now <= Limit;
  }
};

constexpr Decision choose(const Settings& settings, uint64_t scoreCapture, uint64_t availabilityCapture) noexcept {
  if (!settings.enabled()) return {};
  if (scoreCapture != 0 && scoreCapture <= Prefix - Grace) {
    return {Route::Score, scoreCapture, scoreCapture + Grace};
  }
  const uint64_t due = fallbackDue(settings, availabilityCapture);
  return due ? Decision{Route::Fallback, availabilityCapture, due} : Decision{};
}

constexpr uint64_t encode(const Decision& pick) noexcept {
  return pick.route == Route::None ? 0 : (pick.capture << 1) | (pick.route == Route::Fallback);
}

constexpr Decision decode(const Settings& settings, uint64_t value) noexcept {
  const auto capture = value >> 1;
  return value & 1 ? choose(settings, 0, capture) : choose(settings, capture, 0);
}

struct Shared {
  // The availability timestamp can be observed while the score prefix is still
  // open. Only the first due poll selects a route, after score priority applies.
  std::atomic<uint64_t> availability{0};
  std::atomic<uint64_t> selected{0};

  bool rememberAvailability(uint64_t capture) noexcept {
    if (!capture || selected.load()) return false;
    auto prior = availability.load();
    while (!prior || capture < prior) {
      if (availability.compare_exchange_strong(prior, capture)) return true;
    }
    return false;
  }

  Decision selectDue(const Settings& settings, uint64_t scoreCapture, uint64_t now) noexcept {
    auto frozen = selected.load();
    if (!frozen) {
      const auto candidate = choose(settings, scoreCapture, availability.load());
      if (!candidate.ready(now)) return {};
      const auto code = encode(candidate);
      if (selected.compare_exchange_strong(frozen, code)) return candidate;
    }
    const auto candidate = decode(settings, frozen);
    return candidate.ready(now) ? candidate : Decision{};
  }
};

}  // namespace steersmt::phasehybrid

#endif
