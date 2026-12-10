"""One-shot timeout nomination from witnessed cvc5 observations."""

from dataclasses import dataclass
import math
from typing import Mapping


SECOND = 10**9
REQUIRED_RATES = (
    'cpu5_conflict_rate_q50',
    'cpu5_decision_rate_q50',
    'cpu20_conflict_rate_q50',
    'cpu20_decision_rate_q50',
)


def finite_number(value):
    if type(value) not in (int, float):
        return False
    try:
        return math.isfinite(value)
    except OverflowError:
        return False


def native_counters_available(progress):
    cpu = progress.get('process_cpu_s_q50')
    rates = (progress.get(name) for name in REQUIRED_RATES)
    return (finite_number(cpu) and cpu > 0
            and all(finite_number(rate) and rate >= 0 for rate in rates))


@dataclass(frozen=True)
class QueryIdentity:
    pid: int
    process_start_ticks: int
    query_start_ns: int

    def __post_init__(self):
        if any(type(value) is not int or value <= 0
               for value in (self.pid, self.process_start_ticks, self.query_start_ns)):
            raise ValueError('Invalid original query identity')


@dataclass(frozen=True)
class Observation:
    query: QueryIdentity
    captured_ns: int
    ready_ns: int
    progress: Mapping[str, object]


@dataclass(frozen=True)
class OpenWitness:
    query: QueryIdentity
    scan_started_ns: int
    checked_live_ns: int


@dataclass(frozen=True)
class Nomination:
    query: QueryIdentity
    first_high_ns: int
    confirmed_high_ns: int
    capture_ns: int
    original_deadline_ns: int
    score: float


class TimeoutNominationGate:
    """Accept samples after a native collector verifies the original is still open."""

    def __init__(self, query, *, confirmation_s, cutoff=0.45, min_age_s=30,
                 last_nomination_s=360, witness_max_age_ns=SECOND):
        if (type(query) is not QueryIdentity
                or not finite_number(cutoff) or not 0 <= cutoff <= 1
                or any(type(value) is not int for value in
                       (confirmation_s, min_age_s, last_nomination_s, witness_max_age_ns))
                or not 0 < confirmation_s <= last_nomination_s - min_age_s
                or not 0 <= min_age_s < last_nomination_s < 600
                or witness_max_age_ns <= 0):
            raise ValueError('Invalid timeout nomination policy')
        start = query.query_start_ns
        self.query = query
        self.cutoff = cutoff
        self.first_possible_ns = start + min_age_s * SECOND
        self.last_possible_ns = start + last_nomination_s * SECOND
        self.deadline_ns = start + 600 * SECOND
        self.confirmation_ns = confirmation_s * SECOND
        self.witness_max_age_ns = witness_max_age_ns
        self.latest_capture_ns = start - 1
        self.latest_live_ns = start - 1
        self.first_high_ns = None
        self.closed = False

    def close(self, query):
        if query == self.query:
            self.closed = True
            self.first_high_ns = None

    def observe(self, sample, witness, *, predict):
        if (self.closed or type(sample) is not Observation or type(witness) is not OpenWitness
                or sample.query != self.query or witness.query != self.query):
            return None

        clocks = (sample.captured_ns, sample.ready_ns, witness.scan_started_ns, witness.checked_live_ns)
        if any(type(clock) is not int for clock in clocks):
            return None
        captured, ready, scanned, verified = clocks
        if (not self.query.query_start_ns <= captured <= ready <= scanned <= verified < self.deadline_ns
                or verified - ready > self.witness_max_age_ns
                or captured <= self.latest_capture_ns or verified <= self.latest_live_ns):
            return None

        self.latest_capture_ns = captured
        self.latest_live_ns = verified
        if verified > self.last_possible_ns:
            self.close(self.query)
            return None
        if verified < self.first_possible_ns:
            return None
        if not native_counters_available(sample.progress):
            self.first_high_ns = None
            return None

        elapsed_s = (captured - self.query.query_start_ns) / SECOND
        score = predict(sample.progress, elapsed_s)
        if not finite_number(score) or not 0 <= score <= 1:
            raise ValueError('Invalid frozen timeout score')
        if score < self.cutoff:
            self.first_high_ns = None
            return None
        if self.first_high_ns is None:
            self.first_high_ns = verified
            return None
        if verified - self.first_high_ns < self.confirmation_ns:
            return None

        candidate = Nomination(self.query, self.first_high_ns, verified, captured, self.deadline_ns, score)
        self.close(self.query)
        return candidate
