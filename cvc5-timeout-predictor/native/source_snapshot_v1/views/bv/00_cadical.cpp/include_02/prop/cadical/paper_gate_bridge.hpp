#ifndef STEERSMT_CADICAL_PAPER_GATE_BRIDGE_HPP
#define STEERSMT_CADICAL_PAPER_GATE_BRIDGE_HPP

namespace CaDiCaL {
class Solver;
struct Internal;

namespace paper_gate_bridge {

enum Event : unsigned { Enter, Leave, Conflict, Restart, Level, Safe, StructureBoundary };
using Callback = void (*) (void *, Event, unsigned);

bool attach (const Solver *, Callback, void *) noexcept;
void detach (const Solver *, void *) noexcept;

struct Attachment {
  const Solver *solver;
  const Internal *owner;
  Callback callback;
  void *context;
  bool active;
};

// A CVC solver attaches only for its current native solve on its own thread.
// All exact project CaDiCaL class definitions remain unchanged.
extern thread_local Attachment attachment;

class NativeScope {
  bool bound;

public:
  NativeScope (const Solver *solver, const Internal *owner) noexcept
      : bound (attachment.solver == solver && !attachment.owner) {
    if (bound) attachment.owner = owner;
  }
  NativeScope (const NativeScope &) = delete;
  NativeScope &operator= (const NativeScope &) = delete;
  ~NativeScope () {
    if (bound) {
      attachment.owner = nullptr;
      attachment.active = false;
    }
  }
};

inline void phase (const Internal *owner, bool active, unsigned level) {
  Attachment &tap = attachment;
  if (tap.owner != owner || tap.active == active) return;
  tap.active = active;
  tap.callback (tap.context, active ? Enter : Leave, level);
}

inline void event (const Internal *owner, Event kind, unsigned level) {
  const Attachment &tap = attachment;
  if (tap.owner == owner && (tap.active || kind != Safe)) tap.callback (tap.context, kind, level);
}

} // namespace paper_gate_bridge
} // namespace CaDiCaL

#endif
