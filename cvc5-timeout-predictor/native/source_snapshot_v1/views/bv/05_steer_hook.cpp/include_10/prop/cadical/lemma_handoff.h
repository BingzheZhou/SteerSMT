#ifndef STEERSMT_LEMMA_HANDOFF_H
#define STEERSMT_LEMMA_HANDOFF_H

#include <array>
#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace steersmt::lemmahandoff {

enum class Role { Parent, Unguided, Guided };
enum class RefutedSide : uint32_t { Negative = 0, Positive = 1 };
enum class Status {
  Ok, WouldBlock, PeerClosed, WrongRole, InvalidPacket, Duplicate, SystemError
};

struct Proof {
  uint64_t scope = 0;
  uint32_t candidate = 0;
  RefutedSide side = RefutedSide::Negative;
};

// A private pair is created before fork. Each fork adopts exactly one role.
// No literal, expression, response, or trusted-proof enum crosses this channel.
// The packet is 16 explicit little-endian bytes: scope64, candidate32, side32.
// A packet reports a native refutation; it is not itself a proof certificate.
class Channel {
 public:
  static constexpr size_t PacketBytes = 16;

  explicit Channel(uint64_t scope) noexcept : scope_(scope) {
    if (::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC,
                     0, fds_.data()) < 0) {
      error_ = errno;
      fds_ = {{-1, -1}};
    }
  }
  ~Channel() { close(); }
  Channel(const Channel&) = delete;
  Channel& operator=(const Channel&) = delete;
  Channel(Channel&& other) noexcept { take(other); }
  Channel& operator=(Channel&& other) noexcept {
    if (this != &other) { close(); take(other); }
    return *this;
  }

  uint64_t scope() const noexcept { return scope_; }
  int lastError() const noexcept { return error_; }
  bool open() const noexcept { return fds_[0] >= 0 || fds_[1] >= 0; }

  // Borrowed descriptor only: never close it or change its flags externally.
  // Pre-adoption inspection supports tests; normal integration needs no raw IO.
  int borrowedHandle(Role role) const noexcept {
    if (role == Role::Parent) return fds_[0];
    if (role == Role::Unguided) return fds_[1];
    return -1;
  }

  Status adopt(Role role) noexcept {
    if (adopted_) return Status::WrongRole;
    if (role != Role::Parent && role != Role::Unguided && role != Role::Guided)
      return Status::InvalidPacket;
    if (!open()) return Status::SystemError;
    adopted_ = true;
    role_ = role;
    if (role != Role::Parent) closeFd(fds_[0]);
    if (role != Role::Unguided) closeFd(fds_[1]);
    return Status::Ok;
  }

  void close() noexcept { closeFd(fds_[0]); closeFd(fds_[1]); }

  // One syscall, no wait/retry. Even EAGAIN consumes this local report attempt:
  // best-effort delivery may lose a useful lemma, never invent one.
  Status report(uint64_t scope, uint32_t candidate, RefutedSide side) noexcept {
    if (!adopted_ || role_ != Role::Parent || fds_[0] < 0)
      return Status::WrongRole;
    if (scope != scope_ || !valid(candidate, side)) return Status::InvalidPacket;
    const unsigned bit = 1u << (candidate * 2 + static_cast<uint32_t>(side));
    if (attempted_ & bit) return Status::Duplicate;
    attempted_ |= bit;
    std::array<unsigned char, PacketBytes> wire{};
    put(wire.data(), scope, 8);
    put(wire.data() + 8, candidate, 4);
    put(wire.data() + 12, static_cast<uint32_t>(side), 4);
    error_ = 0;
    const ssize_t count = ::send(fds_[0], wire.data(), wire.size(),
                                 MSG_DONTWAIT | MSG_NOSIGNAL);
    if (count == static_cast<ssize_t>(wire.size())) return Status::Ok;
    if (count >= 0) { error_ = EIO; return Status::SystemError; }
    error_ = errno;
    return socketError(error_);
  }

  // Consume at most one datagram. Output changes only for a new valid packet.
  Status receive(Proof& proof) noexcept {
    if (!adopted_ || role_ != Role::Unguided || fds_[1] < 0)
      return Status::WrongRole;
    std::array<unsigned char, PacketBytes> wire{};
    iovec part{wire.data(), wire.size()};
    msghdr message{};
    message.msg_iov = &part;
    message.msg_iovlen = 1;
    error_ = 0;
    const ssize_t count = ::recvmsg(fds_[1], &message, MSG_DONTWAIT | MSG_TRUNC);
    if (count < 0) { error_ = errno; return socketError(error_); }
    if (count == 0) {
      // A zero-byte live-peer packet is malformed, not an EOF proof. poll(0)
      // distinguishes it from EOF without waiting or retrying recvmsg.
      pollfd state{fds_[1], POLLRDHUP, 0};
      const int ready = ::poll(&state, 1, 0);
      if (ready < 0) { error_ = errno; return Status::SystemError; }
      return state.revents & (POLLHUP | POLLRDHUP)
                 ? Status::PeerClosed : Status::InvalidPacket;
    }
    if (count != static_cast<ssize_t>(wire.size())
        || (message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)))
      return Status::InvalidPacket;
    Proof current{get(wire.data(), 8),
                  static_cast<uint32_t>(get(wire.data() + 8, 4)),
                  static_cast<RefutedSide>(get(wire.data() + 12, 4))};
    if (current.scope != scope_ || !valid(current.candidate, current.side))
      return Status::InvalidPacket;
    const unsigned bit = 1u << (current.candidate * 2
                              + static_cast<uint32_t>(current.side));
    if (received_ & bit) return Status::Duplicate;
    received_ |= bit;
    proof = current;
    return Status::Ok;
  }

 private:
  static bool valid(uint32_t candidate, RefutedSide side) noexcept {
    return candidate < 3 && (side == RefutedSide::Negative
                             || side == RefutedSide::Positive);
  }
  static void put(unsigned char* out, uint64_t value, unsigned bytes) noexcept {
    for (unsigned i = 0; i < bytes; ++i) out[i] = (value >> (i * 8)) & 0xffu;
  }
  static uint64_t get(const unsigned char* in, unsigned bytes) noexcept {
    uint64_t value = 0;
    for (unsigned i = 0; i < bytes; ++i) value |= uint64_t(in[i]) << (i * 8);
    return value;
  }
  static Status socketError(int error) noexcept {
    if (error == EAGAIN || error == EWOULDBLOCK) return Status::WouldBlock;
    if (error == EPIPE || error == ECONNRESET || error == ENOTCONN)
      return Status::PeerClosed;
    return Status::SystemError;  // Includes EINTR: never retry internally.
  }
  static void closeFd(int& fd) noexcept {
    const int previous = std::exchange(fd, -1);
    if (previous >= 0) (void)::close(previous);  // Linux close: no EINTR retry.
  }
  void take(Channel& other) noexcept {
    fds_ = other.fds_; other.fds_ = {{-1, -1}};
    scope_ = other.scope_; role_ = other.role_; adopted_ = other.adopted_;
    attempted_ = other.attempted_; received_ = other.received_; error_ = other.error_;
    other.adopted_ = true;
  }
  std::array<int, 2> fds_{{-1, -1}};
  uint64_t scope_ = 0;
  Role role_ = Role::Guided;
  bool adopted_ = false;
  unsigned attempted_ = 0;
  unsigned received_ = 0;
  int error_ = 0;
};

// For C = l1 OR ... OR ln, UNSAT of the negative branch (all not-li)
// permits C. UNSAT of the positive branch C permits each separate unit -li.
// This pure mapping assumes a scope-independent native refutation. It does not
// discharge inherited trail assumptions, validate a lemma, or install clauses.
// Empty C maps to one empty clause for Negative, or zero units for Positive.
inline bool mapRefutation(const std::vector<int>& clause, RefutedSide side,
                          std::vector<std::vector<int>>& consequence) {
  if (side != RefutedSide::Negative && side != RefutedSide::Positive) return false;
  for (int literal : clause) if (literal == 0 || literal == INT_MIN) return false;
  std::vector<std::vector<int>> next;
  if (side == RefutedSide::Negative) next.push_back(clause);
  else for (int literal : clause) next.push_back({-literal});
  consequence.swap(next);
  return true;
}

}  // namespace steersmt::lemmahandoff
#endif
