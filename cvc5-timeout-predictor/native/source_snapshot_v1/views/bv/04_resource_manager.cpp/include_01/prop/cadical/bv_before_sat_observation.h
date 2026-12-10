#ifndef STEERSMT_BV_BEFORE_SAT_OBSERVATION_H
#define STEERSMT_BV_BEFORE_SAT_OBSERVATION_H

#include <array>
#include <cerrno>
#include <cinttypes>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

namespace cvc5::internal::prop::paper_gate::before_sat {

constexpr uint64_t kSecond = 1000000000ULL;
constexpr uint64_t kSampleInterval = 5 * kSecond;
constexpr unsigned kWorkBetweenClockChecks = 4096;

struct Config
{
  int fd = -1;
  uint64_t origin = 0;
  pid_t worker = 0;
};

inline uint64_t monotonicNs() noexcept
{
  const int saved = errno;
  timespec ts{};
  const bool ok = clock_gettime(CLOCK_MONOTONIC, &ts) == 0;
  errno = saved;
  return ok ? static_cast<uint64_t>(ts.tv_sec) * kSecond + ts.tv_nsec : 0;
}

inline Config configure() noexcept
{
  const int saved = errno;
  const char* enabled = std::getenv("CVC5_STEER_BV_BEFORE_SAT_OBSERVE");
  if (!enabled || std::strcmp(enabled, "1"))
  {
    errno = saved;
    return {};
  }
  const char* phase = std::getenv("CVC5_STEER_EAGER_PHASE_COVERAGE");
  const char* llm = std::getenv("CVC5_LLM_ENABLE");
  const char* fdText = std::getenv("CVC5_STEER_BV_BEFORE_SAT_FD");
  const char* clock = std::getenv("CVC5_STEER_EAGER_PHASE_COVERAGE_QUERY_START_NS");
  if (!phase || std::strcmp(phase, "1") || !llm || std::strcmp(llm, "0")
      || !fdText || *fdText < '0' || *fdText > '9'
      || !clock || *clock < '0' || *clock > '9')
  {
    errno = saved;
    return {};
  }
  const pid_t worker = getpid();
  if (syscall(SYS_gettid) != static_cast<long>(worker))
  {
    errno = saved;
    return {};
  }
  char* end = nullptr;
  errno = 0;
  const long fd = std::strtol(fdText, &end, 10);
  bool valid = errno == 0 && *end == '\0' && fd >= 3 && fd <= INT_MAX;
  errno = 0;
  const uint64_t origin = std::strtoull(clock, &end, 10);
  valid = valid && errno == 0 && *end == '\0' && origin > 0
          && origin <= std::numeric_limits<uint64_t>::max() - 600 * kSecond;
  int type = 0;
  socklen_t size = sizeof(type);
  sockaddr_un address{};
  socklen_t addressSize = sizeof(address);
  valid = valid && !getsockname(static_cast<int>(fd), reinterpret_cast<sockaddr*>(&address), &addressSize)
          && address.sun_family == AF_UNIX
          && !getsockopt(static_cast<int>(fd), SOL_SOCKET, SO_TYPE, &type, &size)
          && type == SOCK_DGRAM;
  errno = saved;
  return valid ? Config{static_cast<int>(fd), origin, worker} : Config{};
}

enum class Charge { PREPROCESS, REWRITE, CNF };

enum class Stage
{
  BEFORE_PREPROCESS,
  PREPROCESS,
  PREPROCESS_DONE,
  ASSERT_TO_INTERNAL,
  ASSERT_TO_INTERNAL_DONE,
  PROP_CHECK,
  EAGER_SAT
};

inline const char* stageName(Stage stage) noexcept
{
  switch (stage)
  {
    case Stage::BEFORE_PREPROCESS: return "before_preprocess";
    case Stage::PREPROCESS: return "preprocess_begin";
    case Stage::PREPROCESS_DONE: return "preprocess_end";
    case Stage::ASSERT_TO_INTERNAL: return "assert_to_internal_begin";
    case Stage::ASSERT_TO_INTERNAL_DONE: return "assert_to_internal_end";
    case Stage::PROP_CHECK: return "prop_check_entry";
    case Stage::EAGER_SAT: return "eager_sat_entry";
  }
  return "invalid";
}

class Telemetry
{
 public:
  explicit Telemetry(Config config) noexcept : d_config(config) {}

  void milestone(Stage stage) noexcept
  {
    if (!enabled())
    {
      return;
    }
    d_stage = stage;
    const uint64_t now = monotonicNs();
    if (eligible(now))
    {
      publish(now, true);
    }
    if (stage == Stage::EAGER_SAT)
    {
      d_closed = true;
    }
  }

  void charged(Charge charge) noexcept
  {
    if (!enabled())
    {
      return;
    }
    ++d_counts[static_cast<unsigned>(charge)];
    if (++d_work < kWorkBetweenClockChecks)
    {
      return;
    }
    d_work = 0;
    const uint64_t now = monotonicNs();
    if (eligible(now) && (d_last == 0 || now - d_last >= kSampleInterval))
    {
      publish(now, false);
    }
  }

 private:
  bool enabled() const noexcept { return d_config.fd >= 0 && !d_closed; }
  bool eligible(uint64_t now) const noexcept
  {
    return d_config.origin > 0 && now >= d_config.origin && now >= d_last
           && now - d_config.origin <= 600 * kSecond;
  }

  void publish(uint64_t now, bool milestone) noexcept
  {
    const int saved = errno;
    const pid_t worker = getpid();
    if (worker != d_config.worker)
    {
      d_closed = true;
      errno = saved;
      return;
    }
    d_last = now;
    char payload[576];
    const int n = std::snprintf(
        payload, sizeof(payload),
        "{\"schema\":\"cvc5_bv_before_sat_work_v2\",\"pid\":%ld,\"sequence\":%" PRIu64
        ",\"query_start_ns\":%" PRIu64 ",\"observed_ns\":%" PRIu64
        ",\"milestone\":%s,\"stage\":\"%s\",\"preprocess_charges\":%" PRIu64
        ",\"rewrite_charges\":%" PRIu64 ",\"cnf_charges\":%" PRIu64
        ",\"dropped_before\":%" PRIu64 "}",
        static_cast<long>(worker), ++d_sequence, d_config.origin, now, milestone ? "true" : "false",
        stageName(d_stage), d_counts[0], d_counts[1], d_counts[2], d_dropped);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(payload)
        || send(d_config.fd, payload, static_cast<size_t>(n), MSG_DONTWAIT | MSG_NOSIGNAL) != n)
    {
      ++d_dropped;
    }
    errno = saved;
  }

  Config d_config;
  Stage d_stage = Stage::BEFORE_PREPROCESS;
  std::array<uint64_t, 3> d_counts{};
  bool d_closed = false;
  unsigned d_work = 0;
  uint64_t d_last = 0;
  uint64_t d_sequence = 0;
  uint64_t d_dropped = 0;
};

inline Telemetry& local() noexcept
{
  static thread_local Telemetry observer(configure());
  return observer;
}

}  // namespace cvc5::internal::prop::paper_gate::before_sat
#endif
