"""Passive LIA nomination using one eligible native observation in each late window."""

from .gate import Observation, OpenWitness, SECOND, TimeoutNominationGate, native_counters_available


MILESTONES_S = (120, 200, 300)
WINDOW_S = 15


def elapsed_score(_progress, _age_s):
    return 1.0


class LateArrivalControl:
    """Use the first valid dense native observation per planned window."""

    def __init__(self, query, *, confirmation_s, cutoff=0.45):
        self.gate = TimeoutNominationGate(
            query, confirmation_s=confirmation_s, cutoff=cutoff, min_age_s=MILESTONES_S[0],
        )
        self.query = self.gate.query
        self.deadline_ns = self.gate.deadline_ns
        self.last_possible_ns = self.gate.last_possible_ns
        self.used = set()

    def observe(self, sample, witness, *, predict):
        if (type(sample) is not Observation or type(witness) is not OpenWitness
                or type(sample.captured_ns) is not int
                or not native_counters_available(sample.progress)):
            return None
        elapsed = sample.captured_ns - self.query.query_start_ns
        milestone = next((value for value in MILESTONES_S
                          if value*SECOND <= elapsed < (value+WINDOW_S)*SECOND), None)
        if milestone is None or milestone in self.used:
            return None
        cursor = self.gate.latest_capture_ns
        alarm = self.gate.observe(sample, witness, predict=predict)
        if self.gate.latest_capture_ns > cursor:
            self.used.add(milestone)
        return alarm


class LateArrivalElapsedControl(LateArrivalControl):
    """Match the observation schedule and bypass the score for the time-only control."""

    def observe(self, sample, witness, *, predict=None):
        return super().observe(sample, witness, predict=elapsed_score)
