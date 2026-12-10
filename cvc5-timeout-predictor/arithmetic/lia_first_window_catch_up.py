"""Passive LIA rule that keeps looking when the first capture window is empty."""

from .gate import Observation, OpenWitness, SECOND, TimeoutNominationGate, native_counters_available
from .late_arrival_elapsed_control import MILESTONES_S, WINDOW_S


class LiaFirstWindowCatchUp:
    """Accept one earlier observation before the 200 s confirmation window.

    Once a valid observation is accepted, its score stands even if it is low.
    The later windows, freshness checks, and confirmation delay stay the same.
    """

    def __init__(self, query, *, confirmation_s, cutoff=0.45):
        self.gate = TimeoutNominationGate(query, confirmation_s=confirmation_s,
                                          cutoff=cutoff, min_age_s=MILESTONES_S[0])
        self.query = query
        self.deadline_ns = self.gate.deadline_ns
        self.last_possible_ns = self.gate.last_possible_ns
        first, second, _ = MILESTONES_S
        self.capture_intervals = ((first, second), *((slot, slot + WINDOW_S) for slot in MILESTONES_S[1:]))
        self.accepted_captures = {}

    def observe(self, sample, witness, *, predict):
        if (type(sample) is not Observation or type(witness) is not OpenWitness
                or type(sample.captured_ns) is not int or not native_counters_available(sample.progress)):
            return None
        elapsed = sample.captured_ns - self.query.query_start_ns
        window = next((first for first, end in self.capture_intervals if first * SECOND <= elapsed < end * SECOND),
                      None)
        if window is None or window in self.accepted_captures:
            return None
        last = self.gate.latest_capture_ns
        result = self.gate.observe(sample, witness, predict=predict)
        if self.gate.latest_capture_ns > last:
            self.accepted_captures[window] = elapsed
        return result
