// CPP-private query-call admission only. No native class/Snapshot layout change.
#ifndef STEERSMT_QUERY_CALL_FLOOR_V26_H
#define STEERSMT_QUERY_CALL_FLOOR_V26_H
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>

namespace steersmt::queryfloor {
struct Settings {
  bool valid=true;
  bool explicit_environment=false;
  double seconds=0;
  uint64_t nanoseconds=0;
  bool beyond_nanosecond_range=false;
  bool enabled() const noexcept {return valid&&seconds>0;}
};
inline Settings parse(const char* raw) noexcept {
  Settings out;
  if(!raw)return out;
  out.explicit_environment=true;
  // Keep the common explicit0 path free of strtod/floating-point work.
  if(raw[0]=='0'&&raw[1]=='\0')return out;
  const char* p=raw;
  if(*p=='+')++p;
  bool digits=false;
  while(*p>='0'&&*p<='9'){digits=true;++p;}
  if(*p=='.') {
    ++p;
    while(*p>='0'&&*p<='9'){digits=true;++p;}
  }
  if(!digits){out.valid=false;return out;}
  if(*p=='e'||*p=='E') {
    ++p;if(*p=='+'||*p=='-')++p;
    const char* begin=p;
    while(*p>='0'&&*p<='9')++p;
    if(p==begin){out.valid=false;return out;}
  }
  if(*p){out.valid=false;return out;}
  const int saved_errno=errno;errno=0;char* end=nullptr;
  const double value=std::strtod(raw,&end);const int error=errno;errno=saved_errno;
  if(error||end==raw||!end||*end||!std::isfinite(value)||value<0){out.valid=false;return out;}
  out.seconds=value;
  const long double ns=static_cast<long double>(value)*1000000000.0L;
  // A finite setting beyond the representable clock range remains valid and
  // blocks calls, rather than overflowing a conversion or silently becoming0.
  if(ns>=static_cast<long double>(std::numeric_limits<uint64_t>::max()))
    out.beyond_nanosecond_range=true;
  else out.nanoseconds=static_cast<uint64_t>(std::ceil(ns));
  return out;
}
inline const Settings& settings() {
  static const Settings value=parse(std::getenv("CVC5_STEER_MIN_QUERY_CALL_S"));
  return value;
}
inline bool allows(const Settings& s,uint64_t queryStart,uint64_t now) noexcept {
  if(!s.valid)return false;
  if(!s.enabled())return true;
  return !s.beyond_nanosecond_range&&now>=queryStart&&now-queryStart>=s.nanoseconds;
}
}  // namespace steersmt::queryfloor
#endif
