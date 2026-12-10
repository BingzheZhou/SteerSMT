// Experimental two-head phase model. Independent of the native13 wire ABI.
#ifndef STEERSMT_EXPERIMENTAL_PHASE_MODEL_H
#define STEERSMT_EXPERIMENTAL_PHASE_MODEL_H

#include "prop/cadical/query_risk_numeric_wire.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace steersmt::nativerisk::phase {

constexpr size_t BaseFeatures = 18;
constexpr size_t MaxSupplement = 9;
constexpr size_t MaxFeatures = BaseFeatures + MaxSupplement;
constexpr size_t MaxTerms = 2 * MaxFeatures;
constexpr size_t HeaderBytes = 384;
constexpr size_t HeadBytes = 32 + 32 * MaxTerms;
constexpr size_t PacketBytes = HeaderBytes + 2 * HeadBytes;
constexpr uint64_t BudgetNs = 600 * queryrisk::Second;
constexpr uint64_t OperatingLimitNs = 510 * queryrisk::Second;
constexpr const char* ContractSha = "5073095981e29043b0db3ca68d540cdb89bd6f008fb18b24e614282bd19ca21d";
constexpr double NoCallThreshold = 0x1.0000000000001p+0;  // nextafter(1, +infinity)
static_assert(queryrisk::FeatureCount == 13 && Landmarks.size() == 7);

using Binding = numericwire::Binding;
using Error = numericwire::Error;
using Supplement = std::array<queryrisk::Number, MaxSupplement>;

enum class Variant : uint32_t { History = 1, Publisher = 2 };
enum class Kind : uint32_t { LogValue = 0, MissingMask = 1 };

inline size_t supplementCount(Variant variant) noexcept
{
  return variant == Variant::History ? 9 : 5;
}

struct Decision
{
  double probability;
  double threshold;

  bool recommend() const noexcept { return probability >= threshold; }
};

class Model
{
 public:
  bool valid() const noexcept { return d_queryStartNs != 0; }
  uint64_t queryStartNs() const noexcept { return d_queryStartNs; }
  Variant variant() const noexcept { return d_variant; }

 private:
  struct Term
  {
    uint32_t feature = 0;
    Kind kind = Kind::LogValue;
    double mean = 0;
    double deviation = 0;
    double weight = 0;
  };

  struct Head
  {
    std::array<Term, MaxTerms> terms{};
    size_t count = 0;
    double intercept = 0;
    double threshold = 0;
  };

  uint64_t d_queryStartNs = 0;
  Variant d_variant = Variant::History;
  std::array<Head, 2> d_heads{};

  friend Error decode(const uint8_t*, size_t, const Binding&, Model&) noexcept;
  friend std::optional<Decision> score(const Model&, unsigned, uint64_t, unsigned,
                                       const queryrisk::Features&, const Supplement&) noexcept;
};

inline bool bound(const Binding& binding) noexcept
{
  return numericwire::validBinding(binding)
         && binding.query_start_ns <= std::numeric_limits<uint64_t>::max() - BudgetNs;
}

inline bool coefficient(double value) noexcept
{
  return std::isfinite(value) && std::abs(value) <= 1e6;
}

inline bool scaler(Kind kind, double mean, double deviation) noexcept
{
  if (!std::isfinite(mean) || !std::isfinite(deviation) || mean < 0 || deviation <= 1e-12)
  {
    return false;
  }
  return kind == Kind::LogValue ? mean <= 710 && deviation <= 710
                                : mean <= 1 && deviation <= 1;
}

inline Error decode(const uint8_t* bytes, size_t size, const Binding& binding, Model& model) noexcept
{
  using namespace numericwire;
  model = {};
  if (!bound(binding)) return Error::Binding;
  if (size != PacketBytes || bytes == nullptr) return Error::Size;
  uint8_t hash[32]{};
  digest(bytes, size, hash);
  if (!matchesHash(hash, binding.packet)) return Error::Hash;
  const uint32_t rawVariant = u32(bytes + 28);
  if (std::memcmp(bytes, "C5PHASE1", 8) || u32(bytes + 8) != 1
      || u32(bytes + 12) != HeaderBytes || u32(bytes + 16) != PacketBytes
      || u32(bytes + 20) != HeadBytes || u32(bytes + 24) != 2
      || (rawVariant != uint32_t(Variant::History) && rawVariant != uint32_t(Variant::Publisher))
      || u32(bytes + 36) != MaxTerms || u64(bytes + 40) != binding.query_start_ns
      || u64(bytes + 48) != BudgetNs || u64(bytes + 56) != OperatingLimitNs || u32(bytes + 92))
  {
    return Error::Header;
  }
  Model candidate;
  candidate.d_variant = Variant(rawVariant);
  const size_t featureCount = BaseFeatures + supplementCount(candidate.d_variant);
  if (u32(bytes + 32) != featureCount) return Error::Header;
  for (size_t i = 0; i < Landmarks.size(); ++i)
  {
    if (u32(bytes + 64 + 4 * i) != Landmarks[i]) return Error::Header;
  }
  const char* hashes[] = {binding.actual_profile, binding.actual_source, binding.origin_profile,
                         binding.dataset, binding.model, binding.receipt, binding.validation, ContractSha};
  for (size_t i = 0; i < std::size(hashes); ++i)
  {
    if (!matchesHash(bytes + 96 + 32 * i, hashes[i])) return Error::Header;
  }
  digest(bytes + HeaderBytes, PacketBytes - HeaderBytes, hash);
  if (std::memcmp(hash, bytes + 352, sizeof(hash))) return Error::RowsHash;

  for (size_t ordinal = 0; ordinal < candidate.d_heads.size(); ++ordinal)
  {
    const uint8_t* headBytes = bytes + HeaderBytes + ordinal * HeadBytes;
    auto& head = candidate.d_heads[ordinal];
    const size_t headFeatures = candidate.d_variant == Variant::History && ordinal == 1
                                    ? BaseFeatures
                                    : featureCount;
    head.count = u32(headBytes);
    head.intercept = real(headBytes + 8);
    head.threshold = real(headBytes + 16);
    if (head.count == 0 || head.count > 2 * headFeatures || u32(headBytes + 4) || u64(headBytes + 24)
        || !coefficient(head.intercept) || !std::isfinite(head.threshold)
        || head.threshold < 0 || head.threshold > NoCallThreshold)
    {
      return Error::Numeric;
    }
    int previous = -1;
    for (size_t i = 0; i < head.count; ++i)
    {
      const uint8_t* termBytes = headBytes + 32 + 32 * i;
      const uint32_t feature = u32(termBytes);
      const uint32_t rawKind = u32(termBytes + 4);
      if (feature >= headFeatures || rawKind > 1) return Error::RowIdentity;
      const int order = int(2 * feature + rawKind);
      if (order <= previous) return Error::RowIdentity;
      previous = order;
      auto& term = head.terms[i];
      term = {feature, Kind(rawKind), real(termBytes + 8), real(termBytes + 16), real(termBytes + 24)};
      if (!scaler(term.kind, term.mean, term.deviation) || !coefficient(term.weight)) return Error::Numeric;
    }
    if (!zero(headBytes + 32 + 32 * head.count, 32 * (MaxTerms - head.count))) return Error::Numeric;
  }
  candidate.d_queryStartNs = binding.query_start_ns;
  model = candidate;
  return Error::None;
}

// The input descriptor is borrowed. It must be same-UID, regular, fully
// sealed, read-only and exactly packet-sized. pread leaves its offset intact.
inline Error load(int fd, const Binding& binding, Model& model) noexcept
{
  model = {};
  if (!bound(binding)) return Error::Binding;
  if (fd < 3) return Error::Fd;
  const int flags = fcntl(fd, F_GETFL);
  if (flags < 0) return Error::Fd;
  if ((flags & O_ACCMODE) != O_RDONLY) return Error::Access;
  const int seals = fcntl(fd, numericwire::GetSeals);
  if (seals < 0 || (seals & numericwire::RequiredSeals) != numericwire::RequiredSeals) return Error::Seals;
  struct stat before{}, after{};
  if (fstat(fd, &before) || !S_ISREG(before.st_mode) || before.st_uid != geteuid()) return Error::Stat;
  if (before.st_size != off_t(PacketBytes)) return Error::Size;

  std::array<uint8_t, PacketBytes> bytes{};
  size_t read = 0;
  size_t interruptions = 0;
  while (read < bytes.size())
  {
    const ssize_t count = pread(fd, bytes.data() + read, bytes.size() - read, off_t(read));
    if (count < 0 && errno == EINTR && ++interruptions <= 8) continue;
    if (count <= 0) return Error::Read;
    read += size_t(count);
  }
  if (fstat(fd, &after) || !numericwire::sameStat(before, after)
      || fcntl(fd, numericwire::GetSeals) != seals)
  {
    return Error::Changed;
  }
  return decode(bytes.data(), bytes.size(), binding, model);
}

namespace detail {

// Exact-error partials with final half-even correction, as used by the
// trainer's math.fsum. Each input is already a rounded binary64 product.
class OrderedSum
{
 public:
  void add(double value) noexcept
  {
    size_t used = 0;
    for (size_t i = 0; i < d_used; ++i)
    {
      double part = d_parts[i];
      if (std::abs(value) < std::abs(part)) std::swap(value, part);
      const double sum = value + part;
      const double error = part - (sum - value);
      if (error != 0) d_parts[used++] = error;
      value = sum;
    }
    if (value != 0) d_parts[used++] = value;
    d_used = used;
  }

  double total() const noexcept
  {
    size_t count = d_used;
    if (count == 0) return 0;
    double sum = d_parts[--count];
    double error = 0;
    while (count)
    {
      const double larger = sum;
      const double smaller = d_parts[--count];
      sum = larger + smaller;
      error = smaller - (sum - larger);
      if (error != 0) break;
    }
    if (count && ((error < 0 && d_parts[count - 1] < 0) || (error > 0 && d_parts[count - 1] > 0)))
    {
      const double twice = 2 * error;
      const double corrected = sum + twice;
      if (twice == corrected - sum) sum = corrected;
    }
    return sum;
  }

 private:
  std::array<double, MaxTerms + 1> d_parts{};
  size_t d_used = 0;
};

inline bool nonnegative(const queryrisk::Number& value) noexcept
{
  return value && std::isfinite(*value) && *value >= 0;
}

inline double sigmoid(double value) noexcept
{
  if (value >= 0)
  {
    return 1.0 / (1.0 + std::exp(-value));
  }
  const double exp = std::exp(value);
  return exp / (1.0 + exp);
}

}  // namespace detail

// Caller supplies an admitted native aggregate from the same query and
// capture, and leaves any unproven supplemental field disengaged.
inline std::optional<Decision> score(const Model& model,
                                     unsigned nominalLandmarkS,
                                     uint64_t actualElapsedNs,
                                     unsigned logicId,
                                     const queryrisk::Features& native,
                                     const Supplement& extra) noexcept
{
  if (!model.valid() || actualElapsedNs > OperatingLimitNs || logicId < 1 || logicId > 4
      || !detail::nonnegative(native[8]) || *native[8] < 1 || *native[8] > queryrisk::MaxWorkers
      || std::floor(*native[8]) != *native[8])
  {
    return std::nullopt;
  }
  const int bin = latestDueBin(actualElapsedNs);
  if (bin < 0 || Landmarks[size_t(bin)] != nominalLandmarkS) return std::nullopt;

  std::array<queryrisk::Number, MaxFeatures> raw{};
  for (size_t i = 0; i < native.size(); ++i)
  {
    if (native[i] && !detail::nonnegative(native[i])) return std::nullopt;
    raw[i] = native[i];
  }
  raw[13] = double(actualElapsedNs) / double(queryrisk::Second);
  for (unsigned i = 1; i <= 4; ++i) raw[13 + i] = double(i == logicId);
  const size_t extraCount = supplementCount(model.d_variant);
  const bool requireExtra = model.d_variant != Variant::History || bin < 2;
  for (size_t i = 0; i < extra.size(); ++i)
  {
    if (i < extraCount)
    {
      if ((requireExtra || extra[i].has_value()) && !detail::nonnegative(extra[i])) return std::nullopt;
    }
    else if (extra[i])
    {
      return std::nullopt;
    }
    raw[BaseFeatures + i] = extra[i];
  }

  const auto& head = model.d_heads[bin < 2 ? 0 : 1];
  detail::OrderedSum sum;
  sum.add(head.intercept);
  for (size_t i = 0; i < head.count; ++i)
  {
    const auto& term = head.terms[i];
    const auto& value = raw[term.feature];
    double standardized = 0;
    if (term.kind == Kind::MissingMask)
    {
      standardized = (double(!value) - term.mean) / term.deviation;
    }
    else if (value)
    {
      standardized = (std::log1p(*value) - term.mean) / term.deviation;
    }
    sum.add(standardized * term.weight);
  }
  return Decision{detail::sigmoid(sum.total()), head.threshold};
}

}  // namespace steersmt::nativerisk::phase
#endif  // STEERSMT_EXPERIMENTAL_PHASE_MODEL_H
