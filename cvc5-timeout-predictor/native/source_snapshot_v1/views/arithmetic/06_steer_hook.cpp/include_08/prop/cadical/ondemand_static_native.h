#ifndef STEERSMT_ONDEMAND_STATIC_NATIVE_H
#define STEERSMT_ONDEMAND_STATIC_NATIVE_H

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace steersmt::ondemandstatic {

inline constexpr uint64_t Second = 1000000000ULL;
inline constexpr uint64_t Grace = 15 * Second;
inline constexpr uint64_t LastUsefulElapsed = (600 - 90) * Second - Grace;

inline uint64_t monotonicNs() noexcept {
  timespec now{};
  if (clock_gettime(CLOCK_MONOTONIC, &now) != 0 || now.tv_sec < 0) return 0;
  return uint64_t(now.tv_sec) * Second + uint64_t(now.tv_nsec);
}

inline int fdNumber(const char* text) noexcept {
  if (!text || !*text || (*text == '0' && text[1])) return -1;
  int value = 0;
  while (*text) {
    const int digit = *text++ - '0';
    if (digit < 0 || digit > 9 || value > (std::numeric_limits<int>::max() - digit) / 10)
      return -1;
    value = value * 10 + digit;
  }
  return value >= 3 ? value : -1;
}

struct Pipes {
  int signal = -1;
  int reply = -1;

  bool valid() const noexcept { return signal >= 3 && reply >= 3; }

  static bool endpoint(int fd, int access, struct stat& info) noexcept {
    if (fd < 3) return false;
    const int flags = fcntl(fd, F_GETFL);
    return flags >= 0 && (flags & O_ACCMODE) == access && (flags & O_NONBLOCK)
        && fstat(fd, &info) == 0 && S_ISFIFO(info.st_mode);
  }

  static Pipes fromInherited(const char* signalText, const char* replyText) noexcept {
    const int signalFd = fdNumber(signalText), replyFd = fdNumber(replyText);
    struct stat signalInfo{}, replyInfo{};
    if (!endpoint(signalFd, O_WRONLY, signalInfo) || !endpoint(replyFd, O_RDONLY, replyInfo)
        || (signalInfo.st_dev == replyInfo.st_dev && signalInfo.st_ino == replyInfo.st_ino))
      return {};
    if (fcntl(signalFd, F_SETFD, FD_CLOEXEC) != 0 || fcntl(replyFd, F_SETFD, FD_CLOEXEC) != 0)
      return {};
    return {signalFd, replyFd};
  }
};

// A dead supervisor cannot terminate the solver via SIGPIPE. Restrict signal
// handling to this thread and do not consume a preexisting pending SIGPIPE.
inline bool signalOnce(int fd) noexcept {
  sigset_t mask{}, before{}, pending{};
  if (sigemptyset(&mask) != 0 || sigaddset(&mask, SIGPIPE) != 0
      || pthread_sigmask(SIG_BLOCK, &mask, &before) != 0)
    return false;
  bool written = false;
  if (sigpending(&pending) == 0) {
    const bool alreadyPending = sigismember(&pending, SIGPIPE) == 1;
    const char request = 'R';
    const ssize_t count = write(fd, &request, 1);
    written = count == 1;
    if (count < 0 && errno == EPIPE && !alreadyPending) {
      timespec zero{};
      while (sigtimedwait(&mask, nullptr, &zero) < 0 && errno == EINTR) {}
    }
  }
  (void)pthread_sigmask(SIG_SETMASK, &before, nullptr);
  return written;
}

enum class Reply : uint8_t { Empty, StagedYes, StagedNo, Qualified, Rejected, Invalid, Eof };

struct ReplyObservation {
  Reply terminal = Reply::Empty;
  uint64_t received = 0;
};

struct Shared {
  // A claimed landmark can still be computing. Deliberately skipped
  // landmarks and completed evaluations are the only committed bits.
  std::atomic<uint64_t> committed{0};
  std::atomic<uint64_t> signal_capture{0};
  std::atomic<uint64_t> signal_ns{0};
  std::atomic<uint64_t> ready_capture{0};
  std::atomic<uint64_t> ready_ns{0};
  std::atomic<uint64_t> static_ns{0};
  std::atomic_flag reader = ATOMIC_FLAG_INIT;
  Reply reply = Reply::Empty;  // Only accessed while holding reader.

  void commit(uint64_t bits) noexcept {
    if (bits) committed.fetch_or(bits, std::memory_order_seq_cst);
  }

  bool completedThrough(unsigned bin) const noexcept {
    const uint64_t through = (uint64_t{1} << (bin + 1)) - 1;
    return (committed.load(std::memory_order_seq_cst) & through) == through;
  }

  bool canSignal(uint64_t capture) noexcept {
    uint64_t empty = 0;
    return capture && signal_capture.compare_exchange_strong(empty, capture, std::memory_order_seq_cst);
  }

  bool subsequent(uint64_t capture) const noexcept {
    const uint64_t sent = signal_ns.load(std::memory_order_seq_cst);
    return sent && capture > sent && capture > signal_capture.load(std::memory_order_seq_cst);
  }

  ReplyObservation poll(int fd, uint64_t capture) noexcept {
    if (!subsequent(capture) || reader.test_and_set(std::memory_order_acquire)) return {};
    struct Release {
      std::atomic_flag& reader;
      ~Release() { reader.clear(std::memory_order_release); }
    } release{reader};
    if (reply == Reply::Qualified || reply == Reply::Rejected || reply == Reply::Invalid || reply == Reply::Eof)
      return {};
    for (unsigned readIndex = 0; readIndex < 2; ++readIndex) {
      char bytes[2]{};
      const ssize_t size = read(fd, bytes, sizeof(bytes));
      if (size < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return {};
      if (size == 0) {
        if (reply == Reply::StagedYes) reply = Reply::Qualified;
        else if (reply == Reply::StagedNo) reply = Reply::Rejected;
        else reply = Reply::Eof;
      } else if (size == 1 && reply == Reply::Empty && (bytes[0] == 'Y' || bytes[0] == 'N')) {
        // Wait for writer closure as part of the one-byte contract. A separate
        // later byte must never be interpreted as an earlier qualification.
        reply = bytes[0] == 'Y' ? Reply::StagedYes : Reply::StagedNo;
        continue;
      } else {
        reply = Reply::Invalid;
      }
      const uint64_t received = monotonicNs();
      if (reply == Reply::Qualified) {
        if (received) {
          ready_capture.store(capture, std::memory_order_seq_cst);
          ready_ns.store(received, std::memory_order_seq_cst);
        }
        else reply = Reply::Invalid;
      }
      return {reply, received};
    }
    return {};
  }
};

static_assert(std::atomic<uint64_t>::is_always_lock_free, "shared native policy requires lock-free atomic words");

inline bool withinWindow(uint64_t start, uint64_t now) noexcept {
  return start && now >= start && now - start <= LastUsefulElapsed;
}

inline bool selectStatic(Shared& gate, const std::atomic<uint64_t>& dynamic,
                         uint64_t start, unsigned bin, uint64_t capture,
                         uint64_t readyBeforeEvaluation, uint64_t now) noexcept {
  if (!withinWindow(start, now) || now < capture || !gate.subsequent(capture)
      || !readyBeforeEvaluation || readyBeforeEvaluation > now
      || capture < gate.ready_capture.load(std::memory_order_seq_cst)
      || !gate.completedThrough(bin) || dynamic.load(std::memory_order_seq_cst))
    return false;
  uint64_t empty = 0;
  return gate.static_ns.compare_exchange_strong(empty, now, std::memory_order_seq_cst);
}

inline uint64_t recommendation(const std::atomic<uint64_t>& dynamic, const Shared& gate) noexcept {
  // The second read gives a concurrent positive publication precedence over
  // an older static nomination whenever observed before selecting the path.
  auto value = dynamic.load(std::memory_order_seq_cst);
  if (value) return value;
  const auto fallback = gate.static_ns.load(std::memory_order_seq_cst);
  value = dynamic.load(std::memory_order_seq_cst);
  return value ? value : fallback;
}

}  // namespace steersmt::ondemandstatic

#endif
