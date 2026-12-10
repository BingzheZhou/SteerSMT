#ifndef CVC5_STEERSMT_GUIDED_VERIFICATION_BUDGET_H
#define CVC5_STEERSMT_GUIDED_VERIFICATION_BUDGET_H

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <sys/types.h>

namespace steersmt {
namespace guided_budget {

using Clock = std::chrono::steady_clock;

class Window
{
 public:
  Window() = default;

  // The owning coordinator calls this immediately after its exact-child
  // waitpid(..., WNOHANG). The caller retains all signal and reap authority.
  bool requestCancellationAfterPoll(pid_t pollResult) noexcept
  {
    return pollResult == 0 && d_armed && !d_requested
           && requestCancellationAfterPoll(pollResult, Clock::now());
  }

  bool requestCancellationAfterPoll(
      pid_t pollResult, Clock::time_point now) noexcept
  {
    if (pollResult != 0 || !d_armed || d_requested || now < d_deadline)
    {
      return false;
    }
    d_requested = true;
    return true;
  }

 private:
  friend class Limit;

  explicit Window(Clock::time_point deadline) noexcept
      : d_deadline(deadline), d_armed(true)
  {
  }

  Clock::time_point d_deadline{};
  bool d_armed = false;
  bool d_requested = false;
};

class Limit
{
 public:
  static Limit parse(const char* text) noexcept
  {
    constexpr std::uint32_t maxMilliseconds = 600000;
    std::uint32_t value = 0;
    for (unsigned digits = 0; text != nullptr && *text != '\0'; ++text, ++digits)
    {
      if (*text < '0' || *text > '9' || digits == 6)
      {
        return {};
      }
      value = value * 10 + static_cast<std::uint32_t>(*text - '0');
    }
    Limit limit;
    if (value <= maxMilliseconds)
    {
      limit.d_milliseconds = value;
    }
    return limit;
  }

  static Limit configured() noexcept
  {
    return parse(std::getenv("CVC5_STEER_GUIDED_VERIFY_WALL_MS"));
  }

  explicit operator bool() const noexcept { return d_milliseconds != 0; }

  Window start(bool guided) const noexcept
  {
    return guided && static_cast<bool>(*this) ? start(true, Clock::now())
                                               : Window{};
  }

  Window start(bool guided, Clock::time_point now) const noexcept
  {
    if (guided && static_cast<bool>(*this))
    {
      return Window(now + std::chrono::milliseconds(d_milliseconds));
    }
    return {};
  }

 private:
  std::uint32_t d_milliseconds = 0;
};

}  // namespace guided_budget
}  // namespace steersmt

#endif
