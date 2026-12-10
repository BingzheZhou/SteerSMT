"""Reduce the owned eager BV producer and online acknowledgment streams at two cutoffs."""
from hashlib import sha256
import json
import os
import re
import socket
import struct

from .native_prefix_core import boundary_reconcile, key, packet_identity

SECOND = 10**9
HORIZONS = (240, 360)
PHASE = 'eager_bv_phase_continuous'
RULES = ('continuous_bv60', 'bv_repeat25_same_generation')
SCOPE_SCHEMA = 'owned_eager_cutoff_prefix_v1'
AUTHORITY_FIELDS = ('launch_root_verified', 'continuous_original_ownership_verified',
                    'sole_eligible_producer_inventory_verified', 'owned_channels_verified')
ROUTE_FLAGS = ('eager', 'cadical', 'api0')
REGISTRY = {'driver_direct_qfbv', 'observer_pre_attach', 'observer_attached', 'observer_attach_failed',
            'observer_pre_detach', 'observer_detached', 'observer_detach_failed', 'registry_cutoff',
            'observer_lifecycle_clock_error'}
LEDGER = {'register', 'generation', 'watermark', 'closed'}
COUNTERS = ('generation', 'attempt_high', 'sent', 'data_drops', 'format_failures', 'control_failures',
            'safe_points', 'verified_skips', 'unknown_skips', 'clock_failures', 'epoch_failures',
            'boundaries', 'restarts')


def _int(value, minimum=0):
    return type(value) is int and value >= minimum


def scope_sha256(scope):
    """Stamp exact launch/build/input and root birth with the authoritative original clock."""
    if set(scope) != {'launch_sha256', 'build_sha256', 'input_sha256', 'clock', 'root_handle'}:
        raise ValueError('Need one exact original and immutable launch binding')
    if any(type(scope[name]) is not str or not re.fullmatch('[0-9a-f]{64}', scope[name])
           for name in ('launch_sha256', 'build_sha256', 'input_sha256')):
        raise ValueError('Need genuine digest identities')
    clock, root = scope['clock'], scope['root_handle']
    if (set(clock) != {'query_start_ns', 'query_deadline_ns'} or not _int(clock['query_start_ns'], 1)
        or not _int(clock['query_deadline_ns']) or clock['query_deadline_ns'] - clock['query_start_ns'] != 600 * SECOND):
        raise ValueError('Exact 600-second owning CLOCK_MONOTONIC bounds')
    if (set(root) != {'pid', 'uid', 'euid', 'start_ticks'} or not _int(root['pid'], 1)
        or not _int(root['uid']) or not _int(root['euid']) or type(root['start_ticks']) is not str
        or not re.fullmatch('[0-9]+', root['start_ticks']) or int(root['start_ticks']) == 0):
        raise ValueError('Exact PID birth and UID')
    return sha256(json.dumps(scope, sort_keys=True, separators=(',', ':')).encode('ascii')).hexdigest()


def _valid_control(row):
    if (not isinstance(row, dict) or not _int(row.get('v')) or row['v'] != 1
        or not _int(row.get('pid'), 1) or not _int(row.get('query_start_ns'), 1)):
        return False
    channel, event = row.get('control'), row.get('event')
    if not isinstance(event, str):
        return False
    t0 = row['query_start_ns']
    if channel == 'bv_direct_registry' and event in REGISTRY:
        if not (_int(row.get('tid'), 1) and _int(row.get('observed_ns'), t0)):
            return False
        if event == 'driver_direct_qfbv':
            return all(type(row.get(flag)) is bool for flag in ROUTE_FLAGS) and _int(row.get('native_portfolio_worker_N'))
        return (all(_int(row.get(k), 1) for k in ('context', 'stream', 'lifetime_high'))
                and _int(row.get('birth_ns'), t0) and row['birth_ns'] <= row['observed_ns']
                and row['stream'] <= row['lifetime_high'] and _int(row.get('cutoff_s'))
                and (row['cutoff_s'] in HORIZONS if event == 'registry_cutoff' else row['cutoff_s'] == 0))
    if channel == 'bv_phase_coverage' and event in LEDGER:
        return (all(_int(row.get(k), 1) for k in ('context', 'stream'))
                and _int(row.get('birth_ns'), t0) and _int(row.get('watermark_ns'), row['birth_ns'])
                and _int(row.get('cutoff_s'))
                and (row['cutoff_s'] in HORIZONS if event == 'watermark' else row['cutoff_s'] == 0)
                and all(_int(row.get(k)) for k in COUNTERS) and type(row.get('registration_lost')) is bool)
    return False


def read_control(receiver):
    """Read one control datagram. Leave EAGAIN and custody accounting to the owner."""
    size = struct.calcsize('3i')
    payload, messages, flags, _ = receiver.recvmsg(768, socket.CMSG_SPACE(size))
    manifest = [value for level, kind, value in messages
                if level == socket.SOL_SOCKET and kind == socket.SCM_CREDENTIALS]
    if flags & (socket.MSG_CTRUNC | socket.MSG_TRUNC) or len(manifest) != 1 or len(manifest[0]) != size:
        raise ValueError('Missing complete kernel credentials')
    pid, uid, _ = struct.unpack('3i', manifest[0])
    row = json.loads(payload)
    if (not _valid_control(row) or uid != os.geteuid() or row['pid'] != pid):
        raise ValueError('Malformed or unattributed control datagram')
    return row


def _authority_failure(authority, stamp, horizon, t0, end):
    if authority is None:
        return 'UNKNOWN_EXTERNAL_OWNERSHIP_ABSENT'
    if (not isinstance(authority, dict) or authority.get('scope_sha256') != stamp
        or authority.get('horizon_s') != horizon):
        return 'UNKNOWN_EXTERNAL_OWNERSHIP_SCOPE_MISMATCH'
    if not all(authority.get(flag) is True for flag in AUTHORITY_FIELDS):
        return 'UNKNOWN_EXTERNAL_OWNERSHIP_INCOMPLETE'
    if not _int(authority.get('root_open_through_ns'), t0 + horizon * SECOND) or authority['root_open_through_ns'] >= end:
        return 'UNKNOWN_NO_INDEPENDENT_ROOT_OPEN_WITNESS'
    return None


def reduce_cutoff(scope, phase_input, controls, *, authority=None, earlier=None):
    """Consume private typed observations plus externally verified launch/publisher custody.

    The caller verifies the external authority independently, including origin
    of both receiver streams. This reducer does not sign that authority or
    classify a no-warning verdict. Returned receipts contain no raw evidence.
    """
    stamp = scope_sha256(scope)
    horizon = phase_input.get('horizon_s')
    if type(horizon) is not int or horizon not in HORIZONS:
        raise ValueError('Unknown stated cutoff')
    t0, end = (scope['clock'][k] for k in ('query_start_ns', 'query_deadline_ns'))
    required = phase_input.get('required_policies')
    if not isinstance(required, (tuple, list)) or tuple(required) not in ((RULES[0],), (RULES[1],), RULES):
        raise ValueError('Unknown exact rule combination')
    required = tuple(required)
    receipt = {'schema': SCOPE_SCHEMA, 'scope_sha256': stamp, 'horizon_s': horizon,
               'required_policies': list(required), 'coverage_complete': False}

    def unknown(reason):
        return {**receipt, 'reason': reason}

    cause = _authority_failure(authority, stamp, horizon, t0, end)
    if cause is not None:
        return unknown(cause)
    if horizon == 360 and (
        not isinstance(earlier, dict) or earlier.get('schema') != SCOPE_SCHEMA
        or earlier.get('scope_sha256') != stamp or earlier.get('horizon_s') != 240
        or earlier.get('required_policies') != list(required) or earlier.get('reason') != 'COMPLETE_PREFIX'
        or earlier.get('coverage_complete') is not True
    ):
        return unknown('UNKNOWN_EARLIER_CAUSAL_PREFIX')
    if phase_input.get('clock') != scope['clock'] or phase_input.get('root_handle') != scope['root_handle']:
        return unknown('UNKNOWN_RECEIVER_CLOCK_OR_ROOT_MISMATCH')
    if (phase_input.get('root_identity_conflict') is not False
        or any(not _int(phase_input.get(name)) or phase_input[name] for name in ('invalid_or_overflow_N', 'unowned_frames_N'))
        or phase_input.get('phase_rejections') != {}):
        return unknown('UNKNOWN_RECEIVER_FRAME_FAULT')

    controls = list(controls)
    root_pid = scope['root_handle']['pid']
    for row in controls:
        if not _valid_control(row):
            return unknown('UNKNOWN_MALFORMED_CONTROL_PACKET')
        if row['pid'] != root_pid or row['query_start_ns'] != t0:
            return unknown('UNKNOWN_CONTROL_CLOCK_OR_ROOT_MISMATCH')
        if row['control'] == 'bv_direct_registry' and row['tid'] != root_pid:
            return unknown('UNKNOWN_NON_MAIN_THREAD_CONTROL')
    bound = t0 + horizon * SECOND
    if any(row['event'] == 'observer_lifecycle_clock_error' and row['observed_ns'] <= bound for row in controls):
        return unknown('UNKNOWN_PRODUCER_LIFECYCLE_CLOCK_ERROR')
    announced_lifetimes = sum(row['event'] == 'observer_pre_attach' for row in controls)
    if any(row['event'] == 'registry_cutoff' and row['cutoff_s'] == horizon
           and row['lifetime_high'] > announced_lifetimes for row in controls):
        return unknown('UNKNOWN_PRE_ATTACH_ORDINAL')

    data = phase_input.get('frames')
    evaluated = phase_input.get('acknowledgments')
    if not isinstance(data, list) or not isinstance(evaluated, dict):
        return unknown('UNKNOWN_OWNED_RECEIVER_INPUT')
    claimed_packets = {}
    for row in data:
        if (not isinstance(row, dict) or row.get('frontend') != PHASE or row.get('pid') != root_pid
            or not all(_int(row.get(k), 1) for k in ('context', 'coverage_seq', 'coverage_stream'))
            or not _int(row.get('structure_generation'), 1)
            or not _int(row.get('origin_ns'), t0) or not _int(row.get('end_ns'), row['origin_ns'])
            or not _int(row.get('observed_ns'), row['end_ns']) or row['observed_ns'] > bound):
            return unknown('UNKNOWN_PHASE_PACKET_IDENTITY_OR_CLOCK')
        index = key(row), row['coverage_seq']
        if index in claimed_packets:
            return unknown('UNKNOWN_DUPLICATE_PHASE_SEQUENCE')
        claimed_packets[index] = packet_identity(row)
    if any(index not in claimed_packets or claimed_packets[index] != digest for index, digest in evaluated.items()):
        return unknown('UNKNOWN_ACKNOWLEDGMENT_PACKET_IDENTITY')

    verdict = boundary_reconcile(t0, root_pid, data, controls, h=horizon, evaluated=evaluated)
    if verdict != 'COMPLETE_PREFIX':
        return unknown(verdict)
    if not data:
        return unknown('UNKNOWN_NO_OWNED_POLICY_FRAME')
    return {**receipt, 'coverage_complete': True, 'reason': verdict,
            'owned_phase_packets_N': len(data), 'acknowledged_packets_N': len(evaluated)}
