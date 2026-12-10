#ifndef CVC5_PROP_CADICAL_STEER_HOOK_H
#define CVC5_PROP_CADICAL_STEER_HOOK_H
namespace cvc5::internal::prop::steer {
// Initialized before main, hence inherited by all native portfolio workers.
bool enabled();
bool guidedChild();
void noteBacktrack(unsigned long level);
__attribute__((visibility("default"))) void reportFinalMetrics();
}
#endif
