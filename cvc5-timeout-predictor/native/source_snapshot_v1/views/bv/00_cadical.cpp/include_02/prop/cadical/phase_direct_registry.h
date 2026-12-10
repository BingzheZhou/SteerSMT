#ifndef STEERSMT_EAGER_PHASE_DIRECT_REGISTRY_H
#define STEERSMT_EAGER_PHASE_DIRECT_REGISTRY_H

#include <cvc5/cvc5_export.h>

#include "prop/cadical/phase_coverage_sender.h"

namespace cvc5::internal::prop::paper_gate {

// Defined in the solver core so the driver never owns the lifetime allocator.
extern "C" CVC5_EXPORT void cvc5SteerBvDirectTerminalV1() noexcept;

// In the amended overlay, the executable records only its selected route.
// Lifetime ordinal allocation is owned solely by the CaDiCaL core producer.
inline void recordDirectQfBvRoute(bool eager, bool cadical, bool api0) noexcept
{
  const auto cfg = phaseCoverageConfig();
  if (cfg.fd < 0) return;
  const uint64_t now = nowNs();
  if (now < cfg.queryStart) return;
  const int saved = errno;
  char message[384];
  const int n = std::snprintf(message,sizeof(message),
      "{\"v\":1,\"control\":\"bv_direct_registry\",\"event\":\"driver_direct_qfbv\","
      "\"pid\":%ld,\"tid\":%ld,\"query_start_ns\":%" PRIu64 ",\"observed_ns\":%" PRIu64
      ",\"eager\":%s,\"cadical\":%s,\"api0\":%s,\"native_portfolio_worker_N\":0}",static_cast<long>(getpid()),static_cast<long>(syscall(SYS_gettid)),
      cfg.queryStart,now,eager ? "true" : "false",cadical ? "true" : "false",api0 ? "true" : "false");
  if (n>0 && static_cast<size_t>(n)<sizeof(message))
    (void)send(cfg.fd,message,static_cast<size_t>(n),MSG_DONTWAIT|MSG_NOSIGNAL);
  errno=saved;
}

} // namespace cvc5::internal::prop::paper_gate
#endif
