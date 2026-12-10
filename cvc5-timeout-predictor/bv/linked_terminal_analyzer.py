"""Classify a locally owned QF_BV original and reduce its actually observed prefixes."""

from .terminal_prefix import (AUTHORITY_FIELDS, HORIZONS, RULES, SECOND, TERMINAL,
                             reduce_solved_terminal, scope_sha256, timestamp, valid_terminal_control)
from .cutoff_reducer import _valid_control, reduce_cutoff
from .native_prefix_core import key, packet_identity


STDOUT_SCHEMA = 'owned_query_stdout_capture_v2'
POLICY_SCHEMA = 'cvc5_same_root_eager_bv_passive_acquisition_v1'
SCHEMA = 'local_linked_bv_original_analysis_v1'
RULE_GROUPS = ((RULES[0],), (RULES[1],), RULES)
WITNESS_CLOCKS = ('scan_before_ns', 'read_complete_ns', 'root_observation_before_ns', 'root_observation_after_ns')
NATIVE_AUTHORITY_FIELDS = ('launch_root_verified', 'continuous_original_ownership_verified')


def integer(value, minimum=0):
    return type(value) is int and value >= minimum


def authority_valid(authority, stamp, *, fields=AUTHORITY_FIELDS):
    return (isinstance(authority, dict) and authority.get('scope_sha256') == stamp
            and all(authority.get(flag) is True for flag in fields))


def capture_bound(scope, capture):
    return (isinstance(capture, dict) and capture.get('schema') == STDOUT_SCHEMA
            and capture.get('host_profile_sha256') == scope['launch_sha256']
            and capture.get('root_handle') == scope['root_handle']
            and capture.get('clock') == {'clock': 'CLOCK_MONOTONIC', 'query_budget_ns': 600 * SECOND, **scope['clock']}
            and type(capture.get('job_id')) is str and bool(capture['job_id'])
            and capture.get('errors') == [] and capture.get('final_complete_prefix_scan') is True
            and capture.get('first_seen_is_upper_bound_only') is True
            and capture.get('root_alive_alone_is_query_open') is False
            and all(integer(capture.get(name)) for name in ('sat_unsat_lines', 'unknown_lines', 'error_lines', 'stdout_bytes_scanned')))


def negative_snapshot_time(scope, capture, witness, *, not_before_ns, before_ns=None):
    """Return actual scan-start and root-read-end only for the same append-only root."""
    if not isinstance(witness, dict):
        return None
    start = scope['clock']['query_start_ns']
    if (witness.get('schema') != STDOUT_SCHEMA or witness.get('event') != 'negative_complete_stdout_snapshot'
        or witness.get('clock') != 'CLOCK_MONOTONIC' or witness.get('query_budget_ns') != 600 * SECOND
        or any(witness.get(name) != value for name, value in scope['clock'].items())
        or witness.get('root_handle') != scope['root_handle'] or witness.get('job_id') != capture.get('job_id')
        or witness.get('host_profile_sha256') != scope['launch_sha256']
        or not all(witness.get(flag) is True for flag in ('append_only_verified', 'complete_prefix_scan',
                                                          'owned_root_live_after_scan', 'root_PID_start_UID_match'))
        or witness.get('partial_terminal_candidate') is not False
        or not integer(witness.get('stdout_offset_end')) or not integer(witness.get('stdout_size'))
        or witness['stdout_offset_end'] != witness['stdout_size']
        or witness['stdout_size'] > capture['stdout_bytes_scanned']):
        return None
    times = tuple(witness.get(name) for name in WITNESS_CLOCKS)
    if (not all(integer(value, max(start, not_before_ns)) for value in times)
        or times != tuple(sorted(times)) or (before_ns is not None and times[-1] >= before_ns)):
        return None
    return times[0], times[-1]


def terminal_line(line, capture, values, t0):
    return (isinstance(line, dict) and line.get('event') == 'terminal_line_first_observation'
            and line.get('value') in values and line.get('solver_generation_ns') is None
            and integer(line.get('stdout_offset_end'), 1) and line['stdout_offset_end'] <= capture['stdout_bytes_scanned']
            and integer(line.get('observation_before_ns'), t0)
            and integer(line.get('first_observation_upper_bound_ns'), line['observation_before_ns']))


def classify_native_terminal(scope, capture, return_code, *, authority):
    """Label observations of the unmodified native original within the exact budget."""
    stamp = scope_sha256(scope)
    clock, root = scope['clock'], scope['root_handle']
    t0, deadline = clock['query_start_ns'], clock['query_deadline_ns']
    base = {'state': 'UNKNOWN', 'reason': 'UNKNOWN_NATIVE_OUTCOME', 'verdict': None, 'closure_verified': False,
            'clock': clock, 'root_handle': root, 'solve_upper_ns': None, 'deadline_open_lower_ns': None}
    if not authority_valid(authority, stamp, fields=NATIVE_AUTHORITY_FIELDS) or not capture_bound(scope, capture):
        return {**base, 'reason': 'UNKNOWN_UNBOUND_MAPPED_ROOT_CAPTURE'}
    if type(return_code) is not int or return_code not in (0, 10, 20) or capture['error_lines']:
        return {**base, 'reason': 'UNKNOWN_NATIVE_EXIT_OR_STDOUT_ERROR'}

    answer = capture.get('first_sat_unsat_observation')
    unknown = capture.get('first_unknown_observation')
    if capture['sat_unsat_lines'] == 1 and capture['unknown_lines'] == 0 and unknown is None:
        if (terminal_line(answer, capture, ('sat', 'unsat'), t0)
            and answer['first_observation_upper_bound_ns'] <= deadline
            and return_code in (0, 10 if answer['value'] == 'sat' else 20)):
            return {**base, 'state': 'SOLVED', 'reason': 'VERIFIED_OWNED_NATIVE_VERDICT_IN_BUDGET',
                    'verdict': answer['value'], 'closure_verified': True,
                    'solve_upper_ns': answer['first_observation_upper_bound_ns'] - t0}
        return {**base, 'reason': 'UNKNOWN_VERDICT_NOT_VERIFIED_IN_BUDGET'}
    if capture['sat_unsat_lines'] or answer is not None or return_code != 0:
        return {**base, 'reason': 'UNKNOWN_CONFLICTING_NATIVE_RESPONSE'}

    snapshot = capture.get('deadline_negative_snapshot')
    witness = negative_snapshot_time(scope, capture, snapshot, not_before_ns=deadline)
    if witness is None:
        return {**base, 'reason': 'UNKNOWN_MISSING_EXACT_DEADLINE_OPEN_WITNESS'}
    if not ((capture['unknown_lines'] == 0 and unknown is None)
            or (capture['unknown_lines'] == 1 and terminal_line(unknown, capture, ('unknown',), t0)
                and unknown['observation_before_ns'] >= witness[1]
                and unknown['stdout_offset_end'] > snapshot['stdout_offset_end'])):
        return {**base, 'reason': 'UNKNOWN_UNVERIFIED_POST_DEADLINE_UNKNOWN'}
    return {**base, 'state': 'TIMEOUT600', 'reason': 'VERIFIED_EXACT_ROOT_OPEN_AT_DEADLINE',
            'closure_verified': True, 'deadline_open_lower_ns': witness[0] - t0}


def authenticated_controls(scope, envelopes):
    """Check the clock and schema of packets already SCM-verified by the runner."""
    if not isinstance(envelopes, (list, tuple)) or len(envelopes) > 16384:
        return None
    t0, pid = scope['clock']['query_start_ns'], scope['root_handle']['pid']
    records = []
    previous_received = t0
    for envelope in envelopes:
        if not isinstance(envelope, dict) or set(envelope) != {'packet', 'received_ns'}:
            return None
        row, received = envelope['packet'], envelope['received_ns']
        if not isinstance(row, dict) or row.get('pid') != pid or row.get('query_start_ns') != t0:
            return None
        if row.get('event') == TERMINAL:
            if not valid_terminal_control(row, pid, t0, received):
                return None
        elif not _valid_control(row):
            return None
        if (not integer(row.get('tid', pid), 1) or row.get('tid', pid) != pid
            or not integer(received, max(previous_received, timestamp(row)))):
            return None
        records.append(row)
        previous_received = received
    return records


def cutoff_phase(phase, due):
    """Project only real live, by-cutoff ACK timestamps to the frozen digest interface."""
    frames, acks = phase.get('frames'), phase.get('acknowledgments')
    if not isinstance(frames, list) or not isinstance(acks, dict):
        return None
    accepted = {}
    try:
        records = {(key(row), row['coverage_seq']): row for row in frames}
        if len(records) != len(frames):
            return None
        for index, ack in acks.items():
            if not isinstance(ack, dict) or set(ack) != {'packet_sha256', 'evaluated_ns'}:
                return None
            frame = records[index]
            tick, evaluated = frame['observed_ns'], ack['evaluated_ns']
            if (not integer(tick, 1) or not integer(evaluated, tick) or evaluated > due
                or evaluated >= tick + SECOND or packet_identity(frame) != ack['packet_sha256']):
                return None
            accepted[index] = ack['packet_sha256']
    except (KeyError, TypeError, ValueError):
        return None
    return {**phase, 'acknowledgments': accepted}


def policy_nominations(scope, capture, policy, native):
    if (not isinstance(policy, dict) or policy.get('schema') != POLICY_SCHEMA or policy.get('observer_enabled') is not True
        or policy.get('clock') != scope['clock'] or policy.get('root_handle') != scope['root_handle']
        or policy.get('root_identity_conflict') is not False or policy.get('provider_calls') != 0
        or policy.get('solver_actions') != 0 or not isinstance(policy.get('native'), dict)
        or not set(policy['native']) <= set(RULES)):
        return None
    start, deadline = scope['clock']['query_start_ns'], scope['clock']['query_deadline_ns']
    upper = native['solve_upper_ns']
    out = {}
    for label, value in policy['native'].items():
        if not isinstance(value, dict):
            return None
        witness = negative_snapshot_time(scope, capture, value.get('private_root_witness'),
            not_before_ns=start + 60 * SECOND, before_ns=deadline if upper is None else start + upper)
        if (witness is None or not integer(value.get('actual_open_elapsed_ns'), 60 * SECOND)
            or value['actual_open_elapsed_ns'] != witness[1] - start
            or value.get('remaining_budget_ns') != deadline - witness[1]):
            return None
        out[label] = value['actual_open_elapsed_ns']
    return out


def classify_cutoff(native, proof, times, horizon):
    truth = native['state']
    if times and any(tick <= horizon * SECOND for tick in times):
        return {'SOLVED': 'NATURAL_SOLVE_NOMINATED', 'TIMEOUT600': 'TIMEOUT600_NOMINATED'}.get(truth, 'NOMINATED_WITH_UNKNOWN_NATIVE_TRUTH')
    if truth == 'SOLVED' and native['solve_upper_ns'] <= 60 * SECOND:
        return 'NATURAL_SOLVE_BEFORE_RULE_ENTRY'
    if truth == 'UNKNOWN':
        return 'UNKNOWN_NATIVE_TRUTH'
    if times is None or not proof['coverage_complete']:
        return {'SOLVED': 'NATURAL_SOLVE_WITH_INDETERMINATE_NOMINATION',
                'TIMEOUT600': 'TIMEOUT600_WITH_INDETERMINATE_NOMINATION'}[truth]
    return {'SOLVED': 'NATURAL_SOLVE_WITH_VERIFIED_NO_NOMINATION',
            'TIMEOUT600': 'TIMEOUT600_WITH_VERIFIED_NO_NOMINATION'}[truth]


def analyze_linked_run(scope, capture, return_code, phases, controls, *, authority, cutoff_witnesses, policy=None):
    """Analyze one exact original; no synthetic timestamps, model calls, or raw export."""
    stamp = scope_sha256(scope)
    native = classify_native_terminal(scope, capture, return_code, authority=authority)
    t0, deadline = scope['clock']['query_start_ns'], scope['clock']['query_deadline_ns']
    trusted = authority_valid(authority, stamp) and capture_bound(scope, capture)
    records = authenticated_controls(scope, controls) if trusted else None
    nominations = policy_nominations(scope, capture, policy, native) if records is not None else None
    proofs, labels_by_cutoff, actual_open = {}, {}, {}
    for horizon in HORIZONS:
        due = t0 + horizon * SECOND
        upper = native['solve_upper_ns']
        solve_before_cutoff = upper is not None and t0 + upper <= due
        witness = negative_snapshot_time(scope, capture, cutoff_witnesses.get(horizon),
            not_before_ns=due, before_ns=deadline if upper is None else min(deadline, t0 + upper)) if trusted else None
        actual_open[str(horizon)] = witness[1] - t0 if witness else None
        for labels in RULE_GROUPS:
            field = f'{horizon}:{"|".join(labels)}'
            phase = phases.get(field)
            proof = {'schema': SCHEMA, 'scope_sha256': stamp, 'required_policies': list(labels), 'horizon_s': horizon,
                     'coverage_complete': False, 'reason': 'UNKNOWN_UNVERIFIED_PHASE_OR_CONTROL_INPUT'}
            if solve_before_cutoff and upper <= 60 * SECOND:
                proof.update(coverage_complete=True, reason='VERIFIED_SOLVED_BEFORE_NATIVE_RULE_ENTRY')
            elif (records is not None and isinstance(phase, dict) and phase.get('horizon_s') == horizon
                  and isinstance(phase.get('required_policies'), (list, tuple))
                  and tuple(phase['required_policies']) == labels):
                grants = {'scope_sha256': stamp, **{name: authority[name] for name in AUTHORITY_FIELDS}}
                if solve_before_cutoff:
                    proof = reduce_solved_terminal(scope, phase, records, native, horizon,
                                                   authority={**grants, 'terminal_root_verified': True})
                elif witness is not None:
                    projected = cutoff_phase(phase, due)
                    if projected is not None:
                        earlier = proofs.get(f'240:{"|".join(labels)}')
                        native_end = deadline if upper is None else t0 + upper
                        prior_controls = [row for row in records if row['event'] != TERMINAL
                                          and timestamp(row) <= native_end]
                        proof = reduce_cutoff(scope, projected, prior_controls, earlier=earlier,
                                             authority={**grants, 'horizon_s': horizon, 'root_open_through_ns': witness[0]})
                    else:
                        proof['reason'] = 'UNKNOWN_UNVERIFIED_CAUSAL_ACK'
                else:
                    proof['reason'] = 'UNKNOWN_NO_INDEPENDENT_ROOT_OPEN_WITNESS'
            times = None if nominations is None else [nominations[label] for label in labels if label in nominations]
            proofs[field] = proof
            labels_by_cutoff[field] = classify_cutoff(native, proof, times, horizon)
    return {'schema': SCHEMA, 'scope_sha256': stamp, 'native_terminal': native, 'proofs': proofs,
            'cutoff_labels': labels_by_cutoff, 'cutoff_actual_open_elapsed_ns': actual_open,
            'policy_nomination_elapsed_ns': nominations}
