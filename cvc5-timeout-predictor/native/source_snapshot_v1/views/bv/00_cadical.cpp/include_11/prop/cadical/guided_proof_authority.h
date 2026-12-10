#ifndef CVC5_PROP_CADICAL_GUIDED_PROOF_AUTHORITY_H
#define CVC5_PROP_CADICAL_GUIDED_PROOF_AUTHORITY_H

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>

namespace steersmt::lemmahandoff {

/**
 * One private authority channel per guided fork. A clean OS exit and printed
 * "unsat" alone are insufficient. The direct child must also publish its
 * successful final plain check-sat result through this channel.
 */
class GuidedProofAuthority
{
 public:
  static std::optional<GuidedProofAuthority> create() noexcept
  {
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC,
                   0, sockets) != 0)
    {
      return std::nullopt;
    }
    return GuidedProofAuthority(sockets[0], sockets[1]);
  }

  GuidedProofAuthority(GuidedProofAuthority&& other) noexcept
      : d_coordinator(std::exchange(other.d_coordinator, -1)),
        d_branch(std::exchange(other.d_branch, -1)),
        d_expectedPid(std::exchange(other.d_expectedPid, -1)),
        d_directPid(std::exchange(other.d_directPid, -1))
  {
  }
  GuidedProofAuthority(const GuidedProofAuthority&) = delete;
  GuidedProofAuthority& operator=(const GuidedProofAuthority&) = delete;
  GuidedProofAuthority& operator=(GuidedProofAuthority&&) = delete;

  ~GuidedProofAuthority()
  {
    closeFd(d_coordinator);
    closeFd(d_branch);
  }

  // Call only in the direct guided child immediately after fork().
  void adoptGuidedChild() noexcept
  {
    closeFd(d_coordinator);
    d_directPid = getpid();
  }

  // Call only in the coordinating parent with the exact fork() return.
  void adoptCoordinator(pid_t child) noexcept
  {
    closeFd(d_branch);
    d_expectedPid = child;
  }

  /**
   * Only the final command-result boundary calls this. The boolean is true
   * exactly for a successful plain check-sat with public Result::isUnsat().
   * Closing the endpoint on first observation makes authority one shot even
   * if an unexpected second command is processed.
   */
  void recordFinalCommandResult(bool definitivePlainUnsat) noexcept
  {
    if (d_branch < 0 || d_directPid != getpid())
    {
      return;
    }
    if (definitivePlainUnsat)
    {
      (void) send(d_branch, &s_token, sizeof(s_token), MSG_DONTWAIT | MSG_NOSIGNAL);
    }
    closeFd(d_branch);
  }

  /**
   * Verify at the original owning coordinator immediately after waitpid()
   * observes a definitive normal exit for this branch. A foreign/unfinished
   * wait observation consumes nothing.
   */
  bool confirm(pid_t reapedChild, int waitStatus, std::string_view verdict) noexcept
  {
    if (d_coordinator < 0 || d_expectedPid <= 0 || reapedChild != d_expectedPid)
    {
      return false;
    }
    unsigned char token = 0;
    bool accepted = false;
    if (WIFEXITED(waitStatus) && WEXITSTATUS(waitStatus) == 0 && verdict == "unsat")
    {
      const auto length =
          recv(d_coordinator, &token, sizeof(token), MSG_DONTWAIT | MSG_TRUNC);
      accepted = length == static_cast<ssize_t>(sizeof(token)) && token == s_token;
    }
    closeFd(d_coordinator);
    return accepted;
  }

 private:
  static constexpr unsigned char s_token = 0xA5;

  GuidedProofAuthority(int coordinator, int branch) noexcept
      : d_coordinator(coordinator), d_branch(branch)
  {
  }

  static void closeFd(int& fd) noexcept
  {
    if (fd >= 0)
    {
      // Linux releases the descriptor even if close reports EINTR.
      (void) close(std::exchange(fd, -1));
    }
  }

  int d_coordinator;
  int d_branch;
  pid_t d_expectedPid = -1;
  pid_t d_directPid = -1;
};

}  // namespace steersmt::lemmahandoff

#endif
