#ifndef CVC5_PROP_CADICAL_LATE_VERIFIED_LEMMA_IMPORT_H
#define CVC5_PROP_CADICAL_LATE_VERIFIED_LEMMA_IMPORT_H

#include <cstdlib>
#include <cstring>

namespace steersmt::lateverifiedimport {

// This changes only the remaining-budget prerequisite for an authenticated
// proof receiver and its controlled import boundary. It grants no proof
// authority, creates no new branches, and does not change a query deadline.
inline bool parse(const char* value) noexcept
{
  return value && value[0] == '1' && value[1] == '\0';
}

inline bool enabled() noexcept
{
  static const bool value = parse(std::getenv("CVC5_STEER_LATE_VERIFIED_LEMMA_IMPORT"));
  return value;
}

inline double minimumRemainingSeconds(double originalReserve, bool optIn) noexcept
{
  return optIn ? 10.0 : originalReserve;
}

inline double minimumRemainingSeconds(double originalReserve) noexcept
{
  return minimumRemainingSeconds(originalReserve, enabled());
}

}  // namespace steersmt::lateverifiedimport

#endif
