// CONDITIONAL_UNMEASURED_PENDING_V18: stage-entry telemetry only.
// Included by steer_hook.cpp, never by a cvc5 class/public API header.
#ifndef CVC5__PROP__CADICAL__BOUNDED_STAGE_TELEMETRY_H
#define CVC5__PROP__CADICAL__BOUNDED_STAGE_TELEMETRY_H

#include "vendor/json.hpp"
#include <cerrno>
#include <cfenv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <unistd.h>

namespace cvc5::internal::prop::steer::boundedstage {

static_assert(std::numeric_limits<double>::is_iec559
                  && std::numeric_limits<double>::digits == 53
                  && std::numeric_limits<double>::max_exponent == 1024,
              "pinned stack Grisu2 formatter requires IEEE binary64");

class ScopedEnvironment
{
 public:
  ScopedEnvironment() noexcept : d_errno(errno)
  { d_saved = std::fegetenv(&d_environment) == 0; }
  ~ScopedEnvironment() noexcept
  {
    if (d_saved) (void)std::fesetenv(&d_environment);
    errno = d_errno;
  }
  ScopedEnvironment(const ScopedEnvironment&) = delete;
  ScopedEnvironment& operator=(const ScopedEnvironment&) = delete;

 private:
  int d_errno;
  bool d_saved;
  std::fenv_t d_environment;
};

inline bool writeBytes(int fd, const char* data, size_t length) noexcept
{
  size_t offset = 0;
  while (offset < length)
  {
    const ssize_t count = ::write(fd, data + offset, length - offset);
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) return false;
    offset += static_cast<size_t>(count);
  }
  return true;
}

template <size_t Capacity = 1024>
class Writer
{
 public:
  bool valid() const noexcept { return d_valid; }
  const char* data() const noexcept { return d_data; }
  size_t size() const noexcept { return d_size; }

  Writer& bytes(const char* data, size_t length) noexcept
  {
    if (!d_valid) return *this;
    if (length > Capacity - d_size) { d_valid = false; return *this; }
    for (size_t i = 0; i < length; ++i) d_data[d_size++] = data[i];
    return *this;
  }
  template <size_t Length>
  Writer& literal(const char (&text)[Length]) noexcept
  { return bytes(text, Length - 1); }

  Writer& unsignedInteger(uint64_t value) noexcept
  {
    char digits[20];
    size_t offset = sizeof(digits);
    do { digits[--offset] = char('0' + value % 10); value /= 10; } while (value);
    return bytes(digits + offset, sizeof(digits) - offset);
  }
  Writer& integer(int64_t value) noexcept
  {
    if (value >= 0) return unsignedInteger(static_cast<uint64_t>(value));
    literal("-");
    // Avoid signed negation overflow for INT64_MIN.
    return unsignedInteger(static_cast<uint64_t>(-(value + 1)) + 1);
  }
  Writer& quoted(const char* text, size_t length) noexcept
  {
    literal("\"");
    for (size_t i = 0; i < length && d_valid; ++i)
    {
      const unsigned char c = static_cast<unsigned char>(text[i]);
      if (c == '"') literal("\\\"");
      else if (c == '\\') literal("\\\\");
      else if (c < 0x20)
      {
        constexpr char hex[] = "0123456789abcdef";
        const char escaped[] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]};
        bytes(escaped, sizeof(escaped));
      }
      else bytes(text + i, 1);
    }
    return literal("\"");
  }
  Writer& quoted(const char* text) noexcept
  {
    size_t length = 0;
    while (text[length]) ++length;
    return quoted(text, length);
  }
  Writer& real(double value) noexcept
  {
    if (!d_valid) return *this;
    if (!std::isfinite(value)) { d_valid = false; return *this; }
    // Same IEEE double path as pinned json.hpp serializer; no printf, locale,
    // dynamic JSON object or heap buffer. to_chars is not null-terminated and
    // assumes sufficient capacity: keep the serializer's proven 64-byte bound.
    char digits[64];
    const char* end = ::nlohmann::detail::to_chars(digits, digits + sizeof(digits), value);
    return bytes(digits, static_cast<size_t>(end - digits));
  }
  bool writeLine(int fd) noexcept
  {
    literal("\n");
    if (!d_valid)
    {
      constexpr char error[] = "[steersmt] TELEMETRY_ERROR bounded_stage_serialization_failed\n";
      (void)writeBytes(fd, error, sizeof(error) - 1);
      return false;
    }
    return writeBytes(fd, d_data, d_size);
  }

 private:
  char d_data[Capacity];
  size_t d_size = 0;
  bool d_valid = true;
};

inline bool emitHistory(int fd, int64_t pid, uint64_t sequence,
                        uint64_t generation, uint64_t timestamp,
                        const char* reason) noexcept
{
  Writer<> out;
  out.literal("[steersmt-history] {\"schema_version\":\"cvc5_frontend_identity_v1\",\"pid\":")
      .integer(pid).literal(",\"sequence\":").unsignedInteger(sequence)
      .literal(",\"generation\":").unsignedInteger(generation)
      .literal(",\"monotonic_ns\":").unsignedInteger(timestamp)
      .literal(",\"event\":\"invalidate\",\"reason\":").quoted(reason).literal("}");
  return out.writeLine(fd);
}

// Stage invalidation clears sparseCurrentIdentity before either transition.
// This helper must not be used for ordinary frontend transitions with identity.
inline bool emitSparseTransition(int fd, int64_t pid, uint64_t timestamp,
                                 uint64_t sequence, const char* reason,
                                 const char* identityRole) noexcept
{
  Writer<> out;
  out.literal("[steersmt-sparse-transition] {\"schema_version\":\"sparse_lia_transition_v1\",\"pid\":")
      .integer(pid).literal(",\"monotonic_ns\":").unsignedInteger(timestamp)
      .literal(",\"sparse_event_sequence\":").unsignedInteger(sequence)
      .literal(",\"action\":\"invalidate\",\"reason\":").quoted(reason)
      .literal(",\"identity_role\":").quoted(identityRole)
      .literal(",\"context\":null,\"epoch\":null,\"strategy_id\":null,\"stage_budget_kind\":null}");
  return out.writeLine(fd);
}

inline bool emitStage(int fd, int64_t strategy, const char* kind,
                      bool portfolio, double timeoutMs, uint64_t beforeForkNs,
                      double globalRemaining, double effectiveRemaining) noexcept
{
  Writer<> out;
  out.literal("[steersmt-stage] {\"strategy_id\":").integer(strategy)
      .literal(",\"stage_kind\":").quoted(kind).literal(",\"native_timeout_ms\":");
  if (portfolio) out.real(timeoutMs); else out.literal("null");
  out.literal(",\"stage_start_ns\":");
  if (portfolio) out.unsignedInteger(beforeForkNs); else out.literal("null");
  out.literal(",\"stage_clock_origin\":");
  if (portfolio) out.quoted("parent_before_fork"); else out.quoted("no_native_watchdog");
  out.literal(",\"global_remaining_s\":").real(globalRemaining)
      .literal(",\"effective_remaining_s\":").real(effectiveRemaining).literal("}");
  return out.writeLine(fd);
}

}  // namespace cvc5::internal::prop::steer::boundedstage
#endif
