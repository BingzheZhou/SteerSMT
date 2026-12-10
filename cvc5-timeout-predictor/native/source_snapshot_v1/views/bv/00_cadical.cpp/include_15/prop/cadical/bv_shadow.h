// Shadow-only eager-BV native telemetry. No HTTP, fork, SAT mutation or gate.
#ifndef CVC5__PROP__CADICAL__BV_SHADOW_H
#define CVC5__PROP__CADICAL__BV_SHADOW_H

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <time.h>
#include <unistd.h>
#include <unordered_map>

namespace cvc5::internal::prop::bvshadow {

inline uint64_t monotonicNs()
{
  timespec value{};
  if (clock_gettime(CLOCK_MONOTONIC, &value) != 0) return 0;
  return uint64_t(value.tv_sec) * 1000000000ULL + value.tv_nsec;
}

struct Settings
{
  bool enabled = false;
  bool launcherClock = false;
  uint64_t start = 0;
  int fd = -1;

  Settings()
  {
    const char* mode = std::getenv("CVC5_STEER_MODE");
    enabled = mode && std::strcmp(mode, "shadow") == 0;
    if (!enabled) return;
    // Capture the harness stderr before cvc5 forks portfolio workers and
    // substitutes buffered pipes. Never writes raw formulas or model replies.
    fd = dup(STDERR_FILENO);
    start = monotonicNs();
    if (const char* raw = std::getenv("STEERSMT_RUN_START_NS"))
    {
      char* end = nullptr;
      errno = 0;
      const auto value = std::strtoull(raw, &end, 10);
      if (raw[0] >= '0' && raw[0] <= '9' && end && !*end && !errno
          && value > 0 && value <= start)
      {
        start = value;
        launcherClock = true;
      }
    }
  }
};

// Dynamic initialization occurs on library load, before portfolio redirection.
inline Settings settings;

class Observer
{
 public:
  bool due(uint64_t now, bool force)
  {
    if (!force && d_last && now >= d_last && now - d_last < 250000000ULL)
      return false;
    d_last = now;
    return true;
  }

  template <class Snapshot>
  void emit(const Snapshot& sample,
            uint64_t now,
            uintptr_t context,
            size_t atomCount,
            const char* event,
            unsigned externalVariableCount)
  {
    if (std::strcmp(event, "solve_begin") == 0)
    {
      ++d_solveIndex;
      d_epoch = now;
    }
    timespec cpu{};
    const bool cpuKnown = clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu) == 0;
    const uint64_t cpuNs = uint64_t(cpu.tv_sec) * 1000000000ULL + cpu.tv_nsec;
    const auto count = [&sample](uint64_t value) {
      return sample.available ? std::to_string(value) : std::string("null");
    };
    std::ostringstream out;
    out << std::setprecision(17)
        << "[steersmt-bv-shadow] {\"schema_version\":\"cvc5_bv_native_shadow_v1\""
        << ",\"mode\":\"shadow\",\"pipeline\":\"bitblast_sat\""
        << ",\"theory_proxy\":false,\"api_calls\":0,\"forks\":0"
        << ",\"pid\":" << getpid() << ",\"context\":" << context
        << ",\"solve_index\":" << d_solveIndex << ",\"epoch\":" << d_epoch
        << ",\"monotonic_ns\":" << now
        << ",\"query_elapsed_s\":" << (now >= settings.start ? (now-settings.start)/1e9 : 0.)
        << ",\"query_clock_source\":\""
        << (settings.launcherClock ? "launcher_monotonic" : "library_initialization_monotonic") << '"'
        << ",\"event\":\"" << event << '"'
        << ",\"native_available\":" << (sample.available ? "true" : "false")
        << ",\"in_search\":" << (sample.in_search ? "true" : "false")
        << ",\"in_conflict\":" << (sample.in_conflict ? "true" : "false")
        << ",\"conflicts\":" << count(sample.conflicts)
        << ",\"decisions\":" << count(sample.decisions)
        << ",\"restarts\":" << count(sample.restarts)
        << ",\"propagations\":" << count(sample.search_propagations)
        << ",\"native_trail_size\":" << count(sample.trail_size)
        << ",\"native_decision_level\":" << count(sample.decision_level)
        << ",\"process_cpu_ns\":" << (cpuKnown ? std::to_string(cpuNs) : "null")
        << ",\"mapped_eager_word_atoms\":" << atomCount
        << ",\"external_sat_variables_created\":" << externalVariableCount
        << ",\"mapping_source\":\"existing_cnf_atom_equivalence\""
        << ",\"mapped_atom_assignments\":null,\"mapped_atom_root_fixed\":null"
        << ",\"candidate_eligibility\":\"not_evaluated\""
        << ",\"gate_evaluated\":false,\"would_trigger\":null"
        << ",\"observational_only\":true}\n";
    const std::string line = out.str();
    const int fd = settings.fd >= 0 ? settings.fd : STDERR_FILENO;
    size_t offset = 0;
    while (offset < line.size())
    {
      const ssize_t written = write(fd, line.data()+offset, line.size()-offset);
      if (written < 0 && errno == EINTR) continue;
      if (written <= 0) break;
      offset += size_t(written);
    }
  }

 private:
  uint64_t d_last = 0;
  uint64_t d_epoch = 0;
  uint64_t d_solveIndex = 0;
};
}  // namespace cvc5::internal::prop::bvshadow
#endif
