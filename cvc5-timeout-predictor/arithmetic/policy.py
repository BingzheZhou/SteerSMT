"""Frozen arithmetic decision rules and evidence-aware readout."""

from pathlib import Path

from . import gate, native_observer, portable_score
from .first_fresh_tail import make_forecast_tail
from .late_arrival_elapsed_control import MILESTONES_S
from .runtime_sparse import SparseForecastTail
from .runtime_v6 import ForecastTail


MODEL_SHA = '52a99b24ba65f8ffe4a207399be907223f8c7ff25c85ce6485d3960399accb64'
NS = gate.SECOND
CUTOFF = 240 * NS
LIA_WIDTH = 'first_window_catch_up'
FAMILIES = {
    'QF_LIA': {'20180326-Bromberger': 15, 'nec-smt': 30},
    'QF_LRA': {'LassoRanker': 15, 'meti-tarski': 30},
    'QF_NIA': {'20220315-MathProblems': 15, 'AProVE': 30},
}
SLOTS = {'QF_LRA': (120, 200, 300), 'QF_NIA': (30, 60, 120, 200, 300)}
SPARSE_POLICY_SHA = {
    'QF_LRA': 'd89d1abe88079729a1c7531a822d8ddacc10978292d05aaa1402efa20ddce2a1',
    'QF_NIA': 'eb33006e4192ba16b017b9a4a00c2dd03519f430df2ad137f5e678b800318587',
}
LiaForecastTail = make_forecast_tail(ForecastTail)


def forecast_for(logic, family):
    dwell = FAMILIES[logic][family]
    model = Path(__file__).with_name('model.json').read_bytes()
    infer = portable_score.bind(model, MODEL_SHA, logic=logic, held_family=family)
    if logic == 'QF_LIA':
        base = LiaForecastTail
    else:
        class SparseForecast(SparseForecastTail):
            eligible_slots = SLOTS[logic]
            policy_sha = SPARSE_POLICY_SHA[logic]

        base = SparseForecast

    def build(folder, capture):
        return base(folder, capture, gate, native_observer, infer, logic, dwell)

    return build


def use_bromberger_clock(logic, family):
    return logic == 'QF_LIA' and family == '20180326-Bromberger'


def lia_score_key(family):
    return 'score025' if use_bromberger_clock('QF_LIA', family) else 'score035'


def pick_alert(logic, family, forecast, recheck, timer):
    """Read the first authenticated selection and keep its real elapsed time."""
    if logic == 'QF_LIA':
        key = lia_score_key(family)
        warning = forecast.warnings.get((LIA_WIDTH, key))
        best = None if warning is None else (warning['decision_elapsed_ns'], key)
        if use_bromberger_clock(logic, family) and timer is not None:
            clock = (timer['verified_open_ns'] - forecast.origin, 'clock239')
            if best is None or clock < best:
                best = clock
    else:
        best = None if recheck.result is None else (recheck.result['selected_elapsed_ns'], 'score_then_open')
    if best is None or not 0 < best[0] <= CUTOFF:
        return None
    return {'at_ns': best[0], 'basis': best[1]}


def final_mark(observation):
    alert = observation['nomination']
    if alert is not None:
        return {'state': 'SELECTED', **alert}
    logic = observation['case']['logic']
    family = observation['case']['family']
    terminal = observation['terminal']
    tail = observation['v6'] or {}
    solve = terminal['solve_upper_elapsed_ns']
    if logic == 'QF_LIA':
        # The first window can only arm the score. The timer also starts later.
        if terminal['state'] == 'SOLVED' and type(solve) is int and 0 <= solve < MILESTONES_S[1] * NS:
            return {'state': 'NOT_SELECTED', 'at_ns': None}
        stop = min(solve, CUTOFF) if solve is not None else CUTOFF
        required = {slot for slot in MILESTONES_S if slot * NS < stop}
        captured = tail.get('captures_by_window_start_s', {}).get(LIA_WIDTH, {})
        score_known = tail and not tail['observer_fault'] and required <= set(map(int, captured))
        clock_known = not use_bromberger_clock(logic, family) or (solve is not None and solve < 239 * NS)
        known = score_known and clock_known
    else:
        if logic == 'QF_NIA' and terminal['state'] not in ('SOLVED', 'TIMEOUT'):
            return {'state': 'UNKNOWN', 'at_ns': None}
        earliest = (230 if logic == 'QF_LRA' else 90) * NS
        if observation['v6_selection'] is not None or (solve is not None and solve < earliest):
            return {'state': 'NOT_SELECTED', 'at_ns': None}
        stop = min(solve, CUTOFF) if solve is not None else CUTOFF
        nomination = tail.get('nomination')
        if nomination is not None:
            due = nomination['confirmed_high_elapsed_ns'] + 30 * NS
            known = logic == 'QF_NIA' and (due > CUTOFF or (solve is not None and solve < due))
        else:
            required = {slot for slot in SLOTS[logic] if (slot + 30) * NS <= stop}
            known = tail and not tail['observer_fault'] and required <= set(tail['scored_nominal_slots_s'])
    return {'state': 'NOT_SELECTED' if known else 'UNKNOWN', 'at_ns': None}
