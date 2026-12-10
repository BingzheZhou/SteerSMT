"""Summarize 600 s native outcomes and 240 s decisions from finished run directories."""

import argparse
from collections import Counter
import json
from pathlib import Path

from arithmetic.policy import FAMILIES
from bv.linked_terminal_analyzer import SCHEMA as BV_ANALYSIS_SCHEMA
from bv.observer import REPEAT


LOGICS = ('ALL', *FAMILIES, 'QF_BV')
TRUTHS = ('TIMEOUT', 'NATURAL', 'UNKNOWN')
DECISIONS = ('SELECTED', 'NOT_SELECTED', 'UNKNOWN')
ARITH_TRUTH = {'TIMEOUT': 'TIMEOUT', 'SOLVED': 'NATURAL', 'INDETERMINATE': 'UNKNOWN'}
BV_TRUTH = {'TIMEOUT600': 'TIMEOUT', 'SOLVED': 'NATURAL', 'UNKNOWN': 'UNKNOWN'}
BV_DECISIONS = {
    'NATURAL_SOLVE_NOMINATED': 'SELECTED',
    'TIMEOUT600_NOMINATED': 'SELECTED',
    'NOMINATED_WITH_UNKNOWN_NATIVE_TRUTH': 'SELECTED',
    'NATURAL_SOLVE_BEFORE_RULE_ENTRY': 'NOT_SELECTED',
    'NATURAL_SOLVE_WITH_VERIFIED_NO_NOMINATION': 'NOT_SELECTED',
    'TIMEOUT600_WITH_VERIFIED_NO_NOMINATION': 'NOT_SELECTED',
    'NATURAL_SOLVE_WITH_INDETERMINATE_NOMINATION': 'UNKNOWN',
    'TIMEOUT600_WITH_INDETERMINATE_NOMINATION': 'UNKNOWN',
    'UNKNOWN_NATIVE_TRUTH': 'UNKNOWN',
}
SECOND = 10**9
CUTOFF = 240 * SECOND


def load(path):
    with path.open(encoding='utf-8') as stream:
        return json.load(stream)


def valid_selection(timestamp):
    return type(timestamp) is int and 0 < timestamp <= CUTOFF


def read_arithmetic(report):
    logic, family = report['logic'], report['family']
    if logic not in FAMILIES or family not in FAMILIES[logic]:
        raise ValueError('unknown arithmetic policy family')
    if report['provider_calls'] != 0 or (report['query_budget_s'], report['latest_alert_s']) != (600, 240):
        raise ValueError('expected the 600 s passive run and 240 s policy')
    decision = report['prediction']['state']
    timestamp = report['prediction']['at_ns']
    if decision not in DECISIONS:
        raise ValueError('invalid arithmetic decision')
    if (decision == 'SELECTED' and not valid_selection(timestamp)) or (
        decision != 'SELECTED' and timestamp is not None
    ):
        raise ValueError('invalid arithmetic decision timestamp')
    return logic, ARITH_TRUTH[report['native_state']], decision, timestamp


def read_bv(report):
    analysis = report['analysis']
    clock = report['scope']['clock']
    if (report['provider_calls'] != 0 or report['solver_actions'] != 0
        or analysis['schema'] != BV_ANALYSIS_SCHEMA
        or clock['query_deadline_ns'] - clock['query_start_ns'] != 600 * SECOND
        or analysis['native_terminal']['clock'] != clock):
        raise ValueError('expected a bound 600 s passive BV run')
    field = f'240:{REPEAT}'
    decision = BV_DECISIONS[analysis['cutoff_labels'][field]]
    times = analysis['policy_nomination_elapsed_ns'] or {}
    selected = decision == 'SELECTED'
    if selected != valid_selection(times.get(REPEAT)):
        raise ValueError('BV cutoff decision and nomination timestamp disagree')
    return 'QF_BV', BV_TRUTH[analysis['native_terminal']['state']], decision, times.get(REPEAT) if selected else None


def observation(directory):
    arithmetic_file = directory / 'prediction.json'
    bv_file = directory / 'report.json'
    marker = directory / 'nomination.json'
    live = marker.is_file()
    try:
        if arithmetic_file.is_file() and not bv_file.exists():
            result = read_arithmetic(load(arithmetic_file))
        elif bv_file.is_file() and not arithmetic_file.exists():
            report = load(bv_file)
            result = read_bv(report)
            if report['live_nomination_published'] is not live:
                raise ValueError('BV report and live notification disagree')
        else:
            raise ValueError('expected one finished arithmetic or BV report')
        if live:
            event = load(marker)
            if (event['logic'] != result[0] or event['state'] != 'SELECTED' or event['provider_calls'] != 0
                or not valid_selection(event['at_ns'])):
                raise ValueError('invalid live notification')
            if result[2] == 'SELECTED' and result[3] != event['at_ns']:
                raise ValueError('live notification and final report timestamps disagree')
        return result[:3], live
    except (OSError, ValueError, TypeError, KeyError) as error:
        raise ValueError(f'{directory}: {error}') from error


def evaluate(directories):
    counts = {logic: Counter() for logic in LOGICS}
    emitted = Counter()
    for directory in directories:
        (logic, truth, decision), live = observation(directory)
        for key in (logic, 'ALL'):
            counts[key][truth, decision] += 1
            emitted[key] += live
    return {
        'latest_nomination_s': 240, 'query_budget_s': 600,
        'by_logic': {
            logic: {'runs_N': sum(table.values()), 'notification_files_N': emitted[logic],
                    'by_truth_and_decision': {
                        truth: {decision: table[truth, decision] for decision in DECISIONS}
                        for truth in TRUTHS
                    }}
            for logic, table in counts.items()
        },
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('outputs', nargs='+', type=Path, help='one or more finished run directories')
    args = parser.parse_args()
    directories = [path.resolve() for path in args.outputs]
    if len(set(directories)) != len(directories):
        parser.error('each run directory must be listed once')
    try:
        print(json.dumps(evaluate(directories), sort_keys=True, indent=2))
    except ValueError as error:
        parser.exit(1, f'{error}\n')


if __name__ == '__main__':
    main()
