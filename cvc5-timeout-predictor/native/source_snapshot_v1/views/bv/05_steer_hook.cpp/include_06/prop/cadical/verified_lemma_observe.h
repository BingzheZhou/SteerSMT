#ifndef STEERSMT_VERIFIED_LEMMA_OBSERVE_H
#define STEERSMT_VERIFIED_LEMMA_OBSERVE_H

#include <cstdlib>
#include "prop/cadical/native_attribution_clock.h"

namespace steersmt::proofobserve {

// Experimental, post-certificate application ablation only. This helper is
// never proof authority. The caller has already checked the original scope,
// clean boundary and complete current literal mapping. Neither mode changes
// the channel, fork race, proof queue or restart count. Suppressed consequences
// must not constrain a model whose native SAT assignment never installed them.
enum class Request { Productive, ObserveOnly, Invalid };
enum class Reason { Ok, InvalidValue, MissingTraceIdentity, UnsupportedBackend };
struct Choice {
  bool suppress = false;
  bool configuration_valid = true;
  Reason reason = Reason::Ok;
};

inline Request parse(const char* text) noexcept {
  if (!text || !*text || (text[0]=='0' && !text[1])) return Request::Productive;
  if (text[0]=='1' && !text[1]) return Request::ObserveOnly;
  return Request::Invalid;
}

inline Request requested() noexcept {
  attribution::PreserveErrno preserve;
  return parse(std::getenv("CVC5_STEER_VERIFIED_LEMMA_OBSERVE_ONLY"));
}

inline bool backendSupported(attribution::Backend backend) noexcept {
  return backend==attribution::Backend::CaDiCaL
      || backend==attribution::Backend::MiniSat
      || backend==attribution::Backend::EagerBv;
}

inline Choice choose(Request request, const attribution::Context& context,
                     bool traceEnabled) noexcept {
  if (request==Request::Productive) return {};
  if (request==Request::Invalid) return {false,false,Reason::InvalidValue};
  if (!backendSupported(context.backend)) return {false,false,Reason::UnsupportedBackend};
  if (!traceEnabled || !context.start || context.owner<=0 || context.helper<=0 || context.fd<0)
    return {false,false,Reason::MissingTraceIdentity};
  return {true,true,Reason::Ok};
}

inline Choice chooseCurrent(Request request) noexcept {
  return choose(request,attribution::context(),attribution::enabled());
}

inline const char* reasonName(Reason reason) noexcept {
  switch(reason) {
    case Reason::Ok:return "ok";
    case Reason::InvalidValue:return "invalid_value";
    case Reason::MissingTraceIdentity:return "missing_trace_identity";
    case Reason::UnsupportedBackend:return "unsupported_backend";
  }
  return "invalid_reason";
}

// Best-effort metadata: regular-file write only, <=1024 bytes, no waits or
// retries and no expression or arbitrary env value. The new mode must also
// enable the existing attribution context, otherwise it explicitly falls
// back to the original productive application. Failed writes are unknown.
inline bool eligible(const Choice& choice, uint64_t scope, unsigned candidate,
                     bool negative, size_t clauseCount, bool controlledUnwind,
                     bool wholeBatchVerified, unsigned restartOrdinal=0) noexcept {
  attribution::PreserveErrno preserve;
  if (!scope || candidate>2 || clauseCount<1 || clauseCount>4) return false;
  const auto context=attribution::context();
  const auto at=attribution::monotonicNs();
  if (!at || (context.start && at<context.start)) return false;
  const int fd=context.fd>=0?context.fd:STDERR_FILENO;
  struct stat info{};
  if (::fstat(fd,&info) || !S_ISREG(info.st_mode)) return false;
  attribution::Buffer out;
  out.literal("[steersmt-verified-lemma-observe] {\"schema\":\"verified_lemma_observe_only_v1\",\"event\":\"");
  out.literal(choice.configuration_valid?"WOULD_IMPORT":"CONFIGURATION_REJECTED");
  out.literal("\",\"clock\":\"CLOCK_MONOTONIC\",\"monotonic_ns\":");out.number(at);
  out.literal(",\"query_start_ns\":");if(context.start)out.number(context.start);else out.literal("null");
  out.literal(",\"elapsed_ns\":");if(context.start)out.number(at-context.start);else out.literal("null");
  out.literal(",\"pid\":");out.number(uint64_t(::getpid()));
  out.literal(",\"owner_pid\":");out.optionalPid(context.owner);
  out.literal(",\"helper_pid\":");out.optionalPid(context.helper);
  out.literal(",\"backend\":");out.optionalString(attribution::backendName(context.backend));
  out.literal(",\"scope\":");out.number(scope);
  out.literal(",\"candidate_index\":");out.number(candidate);
  out.literal(",\"refuted_side\":\"");out.literal(negative?"negative":"positive");
  out.literal("\",\"required_clauses\":");out.number(clauseCount);
  out.literal(",\"configuration_valid\":");out.literal(choice.configuration_valid?"true":"false");
  out.literal(",\"reason\":\"");out.literal(reasonName(choice.reason));
  out.literal("\",\"action\":\"");out.literal(choice.suppress?"observe_only":"productive_fallback");
  out.literal("\",\"application_suppressed\":");out.literal(choice.suppress?"true":"false");
  out.literal(",\"controlled_unwind\":");out.literal(controlledUnwind?"true":"false");
  out.literal(",\"whole_batch_verified\":");out.literal(wholeBatchVerified?"true":"false");
  out.literal(",\"restart_ordinal\":");out.number(restartOrdinal);
  out.literal(",\"SAT_validation_ledger_retained\":");out.literal(choice.suppress?"false":"true");
  out.literal(",\"guided_validation_unchanged\":true,\"second_restart_dedup_retained\":true,\"marker_is_not_proof_authority\":true}\n");
  return out.valid && ::write(fd,out.bytes,out.size)==ssize_t(out.size);
}

}  // namespace steersmt::proofobserve
#endif
