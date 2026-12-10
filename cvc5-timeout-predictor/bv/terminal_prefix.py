"""Prove a naturally solved original's producer/evaluator prefix from its route close."""
from .cutoff_reducer import AUTHORITY_FIELDS, HORIZONS, PHASE, ROUTE_FLAGS, RULES, SECOND, _valid_control, scope_sha256
from .native_prefix_core import at_cutoff, event, key, packet_identity


TERMINAL = 'driver_terminal_qfbv'
END_FIELDS = {'v', 'control', 'event', 'pid', 'tid', 'query_start_ns', 'observed_ns', 'lifetime_high',
              'no_active_attachment', 'route_success'}
SCOPE_FIELDS = {'scope_sha256', 'terminal_root_verified', *AUTHORITY_FIELDS}
SCHEMA = 'owned_eager_solved_terminal_prefix_v1'


def timestamp(record):
    return record['observed_ns'] if record['control'] == 'bv_direct_registry' else record['watermark_ns']


def valid_terminal_control(row, root_pid, t0, due):
    """Validate a root terminal record, including a query that opened no lifetime."""
    return (isinstance(row, dict) and set(row) == END_FIELDS
            and row['event'] == TERMINAL and row['control'] == 'bv_direct_registry'
            and all(type(row[name]) is int for name in ('v', 'pid', 'tid', 'query_start_ns', 'observed_ns', 'lifetime_high'))
            and row['v'] == 1 and row['pid'] == row['tid'] == root_pid and row['query_start_ns'] == t0
            and type(due) is int and t0 <= row['observed_ns'] <= due and row['lifetime_high'] >= 0
            and type(row['no_active_attachment']) is bool and type(row['route_success']) is bool)


def terminal_seal(row, root_pid, t0, due):
    return (valid_terminal_control(row, root_pid, t0, due) and row['lifetime_high'] > 0
            and row['no_active_attachment'] is row['route_success'] is True)


def closed_inventory(registry, ledgers, route_finish):
    opened = event(registry, 'observer_pre_attach')
    count = route_finish['lifetime_high']
    ids = {key(row) for row in opened}
    if sorted(row['stream'] for row in opened) != list(range(1, count + 1)) or len(ids) != count:
        return None
    same_root = [item for item in registry if item['event'] != 'driver_direct_qfbv']
    if any(key(item) not in ids or item['lifetime_high'] > count for item in same_root):
        return None
    if any(key(item) not in ids for item in ledgers):
        return None
    for row in opened:
        identity = key(row)
        reg = [item for item in same_root if key(item) == identity]
        ledger = [item for item in ledgers if key(item) == identity]
        pieces = [event(reg, kind) for kind in ('observer_attached', 'observer_pre_detach', 'observer_detached')]
        ledger_pieces = [event(ledger, kind) for kind in ('register', 'closed')]
        if any(len(events) != 1 for events in [*pieces, *ledger_pieces]):
            return None
        if event(reg, 'observer_attach_failed') or event(reg, 'observer_detach_failed') or event(reg, 'observer_lifecycle_clock_error'):
            return None
        attached, pre_detach, detached = [events[0]['observed_ns'] for events in pieces]
        if any(item['birth_ns'] != row['observed_ns'] for item in reg):
            return None
        if any(item['birth_ns'] != attached for item in ledger):
            return None
        register, closed = [events[0]['watermark_ns'] for events in ledger_pieces]
        if (not row['observed_ns'] <= attached == register <= pre_detach <= detached == closed <= route_finish['observed_ns']
            or any(not register <= item['watermark_ns'] <= closed for item in ledger)):
            return None
    return ids


def reduce_solved_terminal(scope, phase, controls, terminal, horizon, *, authority=None):
    """Require an authenticated actual solve and full producer shutdown on one root.

    Authority is supplied by a separately verified custodian. `phase` is one
    rule's or the union's owned evaluator output, and each ACK carries its
    original evaluation time. This function certifies coverage only.
    """
    stamp = scope_sha256(scope)
    if horizon not in HORIZONS or type(horizon) is not int:
        raise ValueError('Expected an adopted validation horizon')
    t0 = scope['clock']['query_start_ns']
    due = t0 + horizon * SECOND
    root = scope['root_handle']
    rules = tuple(phase['required_policies'])
    if rules not in ((RULES[0],), (RULES[1],), RULES):
        raise ValueError('Expected exact Half/repeat policies')
    receipt = {'schema': SCHEMA, 'scope_sha256': stamp, 'horizon_s': horizon,
               'required_policies': list(rules), 'coverage_complete': False}

    def unknown(reason):
        return {**receipt, 'reason': reason}

    if (not isinstance(authority, dict) or set(authority) != SCOPE_FIELDS or authority['scope_sha256'] != stamp
        or any(authority[f] is not True for f in ('terminal_root_verified', *AUTHORITY_FIELDS))):
        return unknown('UNKNOWN_EXACT_TERMINAL_AUTHORITY')
    solved = terminal.get('solve_upper_ns')
    if (terminal.get('state') != 'SOLVED' or terminal.get('verdict') not in ('sat', 'unsat')
        or terminal.get('closure_verified') is not True or terminal.get('root_handle') != root
        or terminal.get('clock') != scope['clock'] or type(solved) is not int or not 60 * SECOND < solved <= horizon * SECOND):
        return unknown('UNKNOWN_NO_VERIFIED_LATE_NATIVE_SOLVE_BY_CUTOFF')
    if (phase.get('clock') != scope['clock'] or phase.get('root_handle') != root
        or phase.get('root_identity_conflict') is not False or phase.get('phase_rejections') != {}
        or any(type(phase.get(k)) is not int or phase[k] != 0 for k in ('invalid_or_overflow_N', 'unowned_frames_N'))):
        return unknown('UNKNOWN_TERMINAL_RECEIVER_FAULT')
    if not controls or not terminal_seal(controls[-1], root['pid'], t0, due):
        return unknown('UNKNOWN_MISSING_FINAL_ROUTE_SEAL')
    finish = controls[-1]
    native = controls[:-1]
    if any(not _valid_control(row) or row['pid'] != root['pid'] or row['query_start_ns'] != t0
           or row.get('tid', root['pid']) != root['pid'] or timestamp(row) > finish['observed_ns'] for row in native):
        return unknown('UNKNOWN_SCOPE_OR_LATE_CONTROL')
    registry = [row for row in native if row['control'] == 'bv_direct_registry']
    ledgers = [row for row in native if row['control'] == 'bv_phase_coverage']
    routes = event(registry, 'driver_direct_qfbv')
    if (len(routes) != 1 or not all(routes[0][name] is True for name in ROUTE_FLAGS)
        or routes[0]['native_portfolio_worker_N'] != 0
        or any(timestamp(row) < routes[0]['observed_ns'] for row in native)):
        return unknown('UNKNOWN_UNVERIFIED_DIRECT_ORIGINAL_ROUTE')
    inventory = closed_inventory(registry, ledgers, finish)
    if inventory is None:
        return unknown('UNKNOWN_FINAL_LIFETIME_INVENTORY_OR_CLOSE')

    frames, acks = phase.get('frames'), phase.get('acknowledgments')
    if not isinstance(frames, list) or not isinstance(acks, dict):
        return unknown('UNKNOWN_MISSING_TERMINAL_PHASE_HISTORY')
    checked, evaluated = {}, {}
    for frame in frames:
        if (frame.get('frontend') != PHASE or frame.get('pid') != root['pid']
            or any(type(frame.get(k)) is not int for k in ('context', 'coverage_stream', 'coverage_seq', 'structure_generation',
                                                          'origin_ns', 'end_ns', 'observed_ns'))
            or min(frame['context'], frame['coverage_stream'], frame['coverage_seq'], frame['structure_generation']) <= 0
            or not t0 <= frame['origin_ns'] <= frame['end_ns'] <= frame['observed_ns'] < t0 + solved
            or frame['observed_ns'] > finish['observed_ns']):
            return unknown('UNKNOWN_MALFORMED_OR_POST_SOLVE_PHASE_FRAME')
        index = key(frame), frame['coverage_seq']
        if index in checked:
            return unknown('UNKNOWN_DUPLICATE_PHASE_FRAME')
        checked[index] = frame
    for index, acknowledgment in acks.items():
        if index not in checked or type(acknowledgment) is not dict or set(acknowledgment) != {'packet_sha256', 'evaluated_ns'}:
            return unknown('UNKNOWN_UNBOUND_TERMINAL_ACK')
        frame = checked[index]
        clock = acknowledgment['evaluated_ns']
        if (type(clock) is not int or not frame['observed_ns'] <= clock < t0 + solved
            or clock >= frame['observed_ns'] + SECOND or acknowledgment['packet_sha256'] != packet_identity(frame)):
            return unknown('UNKNOWN_INVALID_OR_LATE_EVALUATION')
        evaluated[index] = acknowledgment['packet_sha256']
    status = at_cutoff(frames, ledgers, cutoff_s=horizon, t0=t0, inventory=inventory,
                       inventory_verified=True, evaluated=evaluated)
    if status != 'COMPLETE_PREFIX':
        return unknown(status)
    if not frames:
        return unknown('UNKNOWN_NO_OWNED_POLICY_FRAME')
    return {**receipt, 'coverage_complete': True, 'reason': 'COMPLETE_CLOSED_PREFIX',
            'solve_upper_ns': solved, 'lifetime_N': len(inventory), 'phase_N': len(frames), 'real_acks_N': len(evaluated)}
