#ifndef STEERSMT_PAPER_GATE_OBSERVER_H
#define STEERSMT_PAPER_GATE_OBSERVER_H

#include "paper_timeout_gate.h"
#include <cerrno>
#include <climits>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

namespace cvc5 { namespace internal { namespace prop { namespace paper_gate {

inline int observerFd() noexcept {
  static const int fd = []() -> int {
    const char* flag = std::getenv("CVC5_STEER_PAPER_GATE_OBSERVE");
    const char* text = std::getenv("CVC5_STEER_PAPER_GATE_FD");
    if (!flag || std::strcmp(flag,"1") || !text || !*text) return -1;
    char* end = nullptr;
    long slot = std::strtol(text,&end,10);
    if (*end || slot < 3 || slot > INT_MAX) return -1;
    int kind = 0;
    socklen_t size = sizeof(kind);
    sockaddr_un addr{};
    socklen_t addr_size = sizeof(addr);
    if (getsockname(static_cast<int>(slot),reinterpret_cast<sockaddr*>(&addr),&addr_size) ||
        addr.sun_family != AF_UNIX ||
        getsockopt(static_cast<int>(slot),SOL_SOCKET,SO_TYPE,&kind,&size) ||
        (kind != SOCK_DGRAM && kind != SOCK_SEQPACKET)) return -1;
    return static_cast<int>(slot);
  }();
  return fd;
}

inline bool enabled() noexcept {
  const int saved_errno = errno;
  bool result = observerFd() >= 0;
  errno = saved_errno;
  return result;
}

inline uint64_t nowNs() noexcept {
  timespec t{};
  if (clock_gettime(CLOCK_MONOTONIC,&t)) return 0;
  return uint64_t(t.tv_sec)*1000000000ULL + uint64_t(t.tv_nsec);
}

// Call only at a native safe point. Each connected AF_UNIX record is atomic.
// The owner supplies peer credentials, a query birth, and its original deadline.
// Neither backpressure nor closing the reader can block or kill the solver.
inline void emit(const char* frontend, const void* solver, const Evidence& e) noexcept {
  const int saved_errno = errno;
  int fd = observerFd();
  if (fd >= 0 && e.fresh && e.ready) {
    char line[600];
    int n = std::snprintf(line,sizeof(line),
        "{\"v\":1,\"frontend\":\"%s\",\"pid\":%ld,\"context\":%" PRIuPTR
        ",\"origin_ns\":%" PRIu64 ",\"end_ns\":%" PRIu64 ",\"observed_ns\":%" PRIu64
        ",\"conflicts_total\":%" PRIu64 ",\"reference_conflicts\":%" PRIu64
        ",\"recent_conflicts\":%" PRIu64 ",\"restarts_total\":%" PRIu64
        ",\"recent_max_level\":%u,\"current_level\":%u,\"eligible\":%s}",
        frontend,static_cast<long>(getpid()),reinterpret_cast<uintptr_t>(solver),
        e.origin_ns,e.end_ns,e.observed_ns,e.conflicts_total,e.reference_conflicts,
        e.recent_conflicts,e.restarts_total,e.recent_max_level,e.current_level,
        e.eligible ? "true" : "false");
    if (n > 0 && static_cast<size_t>(n) < sizeof(line))
      (void)send(fd,line,static_cast<size_t>(n),MSG_DONTWAIT | MSG_NOSIGNAL);
  }
  errno = saved_errno;
}

}}}}  // namespace cvc5::internal::prop::paper_gate
#endif
