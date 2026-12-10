"""Use dense cvc5 progress frames only with a fresh negative stdout scan."""

import json

from .gate import Observation, OpenWitness, SECOND, finite_number


PREFIX = b'[steersmt-forecast-v6] '
INPUT_LOGICS = {'QF_LIA': 1, 'QF_LRA': 2, 'QF_NIA': 3, 'QF_BV': 4}
FEATURES = (
    'conflicts_q50',
    'decisions_q50',
    'process_cpu_s_q50',
    'native_trail_size_q50',
    'cpu5_conflict_rate_q50',
    'cpu5_decision_rate_q50',
    'cpu20_conflict_rate_q50',
    'cpu20_decision_rate_q50',
    'fresh_observed_workers',
    'stale_observed_workers',
    'registered_unknown_workers',
    'explicit_retired_workers',
    'population_unknown',
)
FIELDS = {
    'schema', 'mode', 'provider_calls', 'query_start_ns', 'capture_ns', 'ready_ns', 'nominal_s',
    'publisher_pid', 'input_logic_id', 'host_profile_sha256', 'capacity_or_identity_fault', 'features',
}


def unique_fields(items):
    result = dict(items)
    if len(result) != len(items):
        raise ValueError('Duplicated native forecast field')
    return result


def observe_frame(line, scan, *, gate, expected_root, job_id, profile, logic, predict):
    """Bind a complete frame and a subsequent same-query stdout witness."""
    if not line.startswith(PREFIX):
        return None
    if not line.endswith(b'\n') or len(line) > 2304:
        raise ValueError('Expected one complete native forecast frame')
    row = json.loads(line[len(PREFIX):], object_pairs_hook=unique_fields)
    if (type(row) is not dict or row.keys() != FIELDS
            or row['schema'] != 'cvc5_native_timeout_forecast_vector_v6' or row['mode'] != 'observe'
            or type(row['provider_calls']) is not int or row['provider_calls'] != 0
            or row['host_profile_sha256'] != profile or row['input_logic_id'] != INPUT_LOGICS[logic]
            or row['query_start_ns'] != gate.query.query_start_ns
            or type(row['capacity_or_identity_fault']) is not bool):
        raise ValueError('Native forecast scope mismatch')
    capture, ready, slot, publisher = (row[key] for key in
                                       ('capture_ns', 'ready_ns', 'nominal_s', 'publisher_pid'))
    elapsed = capture - gate.query.query_start_ns if type(capture) is int else -1
    if (not all(type(value) is int for value in (capture, ready, slot, publisher))
            or publisher <= 0 or 30 + 5 * ((elapsed - 30 * SECOND) // (5 * SECOND)) != slot
            or not 30 <= slot <= 360 or not capture <= ready <= gate.last_possible_ns):
        raise ValueError('Native forecast clock or publisher mismatch')
    features = row['features']
    if (type(features) is not list or len(features) != len(FEATURES)
            or any(value is not None and (not finite_number(value) or value < 0) for value in features)):
        raise ValueError('Invalid native forecast feature vector')
    if (type(scan) is not dict or scan.get('event') != 'negative_complete_stdout_snapshot'
            or scan.get('job_id') != job_id or scan.get('host_profile_sha256') != profile
            or scan.get('root_handle') != expected_root
            or scan.get('query_start_ns') != gate.query.query_start_ns
            or scan.get('query_deadline_ns') != gate.deadline_ns
            or scan.get('complete_prefix_scan') is not True or scan.get('append_only_verified') is not True
            or scan.get('root_PID_start_UID_match') is not True or scan.get('owned_root_live_after_scan') is not True
            or scan.get('partial_terminal_candidate') is not False):
        return None
    if (type(expected_root) is not dict or expected_root.get('pid') != gate.query.pid
            or str(expected_root.get('start_ticks')) != str(gate.query.process_start_ticks)):
        return None

    progress = {} if row['capacity_or_identity_fault'] else dict(zip(FEATURES, features))
    sample = Observation(gate.query, capture, ready, progress)
    witness = OpenWitness(gate.query, scan.get('scan_before_ns'), scan.get('root_observation_after_ns'))
    return gate.observe(sample, witness, predict=predict)
