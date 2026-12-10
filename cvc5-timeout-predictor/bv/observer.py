"""Collect native safe-point datagrams within one original solver invocation."""
import json
import os
import socket
import struct

NS = 10**9
FRONTENDS = {'minisat_cdclt', 'cadical_cdclt', 'eager_bv', 'eager_bv_phase_continuous'}
COUNT_FIELDS = ('pid', 'context', 'origin_ns', 'end_ns', 'observed_ns', 'conflicts_total',
                'reference_conflicts', 'recent_conflicts', 'restarts_total',
                'recent_max_level', 'current_level')


def channel():
    receiver, sender = socket.socketpair(socket.AF_UNIX, socket.SOCK_DGRAM)
    receiver.setsockopt(socket.SOL_SOCKET, socket.SO_PASSCRED, 1)
    receiver.setblocking(False)
    return receiver, sender


def recv_frame(receiver):
    cred_size = struct.calcsize('3i')
    data, control, flags, _ = receiver.recvmsg(768, socket.CMSG_SPACE(cred_size))
    if flags & (socket.MSG_CTRUNC | socket.MSG_TRUNC):
        raise ValueError('Incomplete kernel datagram')
    creds = [value for level, kind, value in control if level==socket.SOL_SOCKET and kind==socket.SCM_CREDENTIALS]
    if len(creds)!=1 or len(creds[0])!=cred_size:
        raise ValueError('Missing kernel sender identity')
    pid,uid,_ = struct.unpack('3i',creds[0])
    f = json.loads(data)
    if (uid!=os.geteuid() or not isinstance(f,dict) or f.get('v')!=1 or
        f.get('frontend') not in FRONTENDS or type(f.get('eligible')) is not bool or
        any(type(f.get(k))!=int or f[k]<0 for k in COUNT_FIELDS) or f['pid']!=pid or
        f['context']==0 or f['origin_ns']<=0):
        raise ValueError('Malformed or misattributed safe-point frame')
    return f


def qualifies(f, divisor):
    return (f['conflicts_total']>=10000 and f['restarts_total']>=1 and
            f['current_level']<=5000 and f['recent_max_level']<=5000 and
            0<f['recent_conflicts'] and divisor*f['recent_conflicts']<f['reference_conflicts'])


class OnlineNomination:
    """One irreversible claim per original; caller owns clocks, process births and stdout."""

    def __init__(self, query_start_ns, deadline_ns, *, divisor=2, earliest_s=20, allow_eager_bv=False):
        if deadline_ns-query_start_ns!=600*NS or divisor not in (2,4) or earliest_s not in (20,60):
            raise ValueError('Unknown preregistered original clock or paper gate variant')
        self.t0, self.deadline = query_start_ns,deadline_ns
        self.divisor,self.earliest_s,self.allow_eager = divisor,earliest_s,allow_eager_bv
        self.claimed = False
        self.ends = {}

    def observe(self, frame, *, now_ns, live_worker_birth, open_original_since):
        # Both callbacks refer to the same original subprocess tree. The latter
        # must refresh stdout and root ownership after the frame is received.
        if self.claimed or now_ns>=self.deadline:
            return None
        end,origin,observed = (frame[k] for k in ('end_ns','origin_ns','observed_ns'))
        if (not self.t0<=origin<=end<=observed<=now_ns or (end-origin)%NS or
            end-origin<20*NS or observed-end>=NS or
            frame['reference_conflicts']+frame['recent_conflicts']>frame['conflicts_total'] or
            qualifies(frame,2)!=frame['eligible']):
            raise ValueError('Inconsistent native event counts or solver clock')
        if (frame['frontend']=='eager_bv' and not self.allow_eager) or now_ns-observed>=NS:
            return None
        birth = live_worker_birth(frame['pid'])
        if birth is None:
            return None
        key = (frame['pid'],birth,frame['frontend'],frame['context'],origin)
        if self.ends.get(key,0)>=end:
            return None
        self.ends[key]=end
        if end-self.t0<self.earliest_s*NS or not qualifies(frame,self.divisor):
            return None
        checked = open_original_since(now_ns)
        if (checked is None or not now_ns<=checked<self.deadline or checked-observed>=NS or
            live_worker_birth(frame['pid'])!=birth):
            return None
        self.claimed = True
        return dict(event='ONLINE_PAPER_TIMEOUT_NOMINATION',source=frame,worker_birth=birth,
                    query_start_ns=self.t0,query_deadline_ns=self.deadline,observed_open_ns=checked,
                    remaining_ns=self.deadline-checked,divisor=self.divisor,earliest_s=self.earliest_s,
                    allow_eager_bv=self.allow_eager,provider_calls=0)


import time

MAX_FRAMES = 16384

class SolverGateTap:
    """One private datagram channel per original query; preserve root solving."""

    def __init__(self, observer_enabled):
        self.enabled = observer_enabled
        self.receiver = self.sender = None
        self.output = None
        self.counts = {}
        self.nominations = {}
        self.invalid = self.unowned = 0
        self.frame_n = 0
        if self.enabled:
            self.receiver, self.sender = channel()

    def close(self):
        for fd in (self.receiver, self.sender):
            if fd is not None:
                fd.close()
        if self.output is not None and not self.output.closed:
            self.output.close()

    def env(self, current):
        if not self.enabled:
            return current
        return {**current, 'CVC5_STEER_PAPER_GATE_OBSERVE': '1',
                'CVC5_STEER_PAPER_GATE_FD': str(self.sender.fileno())}

    def pass_fds(self, original):
        return (*original, self.sender.fileno()) if self.enabled else original

    def init(self, supervisor):
        begin = supervisor.job['query_clock']['query_start_ns']
        end = supervisor.job['query_clock']['query_deadline_ns']
        self.policies = {
            'paper_half20': OnlineNomination(begin, end),
            'quarter60': OnlineNomination(begin, end, divisor=4, earliest_s=60),
            'half20_with_eager_bv': OnlineNomination(begin, end, allow_eager_bv=True),
        }

    def drain(self, supervisor, currently_owned):
        if not self.enabled:
            return
        self.start_events_if_ready(supervisor)
        for _ in range(64):
            try:
                frame = recv_frame(self.receiver)
            except BlockingIOError:
                break
            except (ValueError, UnicodeError):
                self.invalid += 1
                continue
            arrived = time.monotonic_ns()
            self.frame_n += 1
            if self.frame_n > MAX_FRAMES:
                self.invalid += 1
                continue
            proc = currently_owned.get(frame['pid'])
            identity = self.read_owned(frame['pid']) if proc is not None else None
            counts = self.counts.setdefault(frame['frontend'], {
                'frames_N': 0, 'owned_frames_N': 0, 'paper_predicate_true_N': 0, 'first_complete_window_s': None})
            counts['frames_N'] += 1
            if (identity is None or identity.get('uid') != os.getuid() or identity.get('euid') != os.geteuid()
                or not proc.get('start_ticks') or str(proc['start_ticks']) != str(identity.get('start_ticks'))
                or identity.get('state') in {'X', 'Z'}):
                self.unowned += 1
                continue
            birth = str(proc['start_ticks'])
            counts['owned_frames_N'] += 1
            counts['paper_predicate_true_N'] += int(frame['eligible'])
            if counts['first_complete_window_s'] is None:
                counts['first_complete_window_s'] = (frame['end_ns'] - supervisor.job['query_clock']['query_start_ns']) / NS

            def worker_birth(pid):
                fresh = self.read_owned(pid)
                if (fresh is None or str(fresh.get('start_ticks')) != birth or fresh.get('uid') != os.getuid()
                    or fresh.get('euid') != os.geteuid() or fresh.get('state') in {'X', 'Z'}):
                    return None
                return birth

            def open_after(when):
                observer = getattr(supervisor, 'stdout_capture', None)
                if observer is None or observer.disabled:
                    return None
                observer.scan(force=True)
                evidence = observer.last_negative
                if (not observer.disabled and evidence is not None and evidence['scan_before_ns'] >= when
                    and evidence['root_handle'] == observer.root and evidence['owned_root_live_after_scan']
                    and evidence['complete_prefix_scan'] and not evidence['partial_terminal_candidate']):
                    return evidence['root_observation_after_ns']
                return None

            try:
                for name, policy in self.policies.items():
                    claim = policy.observe(frame, now_ns=arrived, live_worker_birth=worker_birth,
                                           open_original_since=open_after)
                    if claim is not None:
                        stdout = supervisor.stdout_capture
                        self.nominations[name] = {**claim, 'open_stdout_witness': dict(stdout.last_negative)}
                self.write({'event': 'OWNED_NATIVE_PAPER_WINDOW', 'frame': frame, 'received_ns': arrived,
                            'worker_start_ticks': birth})
            except ValueError:
                self.invalid += 1

    def start_events_if_ready(self, supervisor):
        if self.output is not None:
            return
        target = supervisor.directory / 'paper_gate_frames.jsonl'
        self.output = target.open('x', encoding='utf8')
        os.fchmod(self.output.fileno(), 0o600)

    def write(self, record):
        self.output.write(json.dumps(record, sort_keys=True, separators=(',', ':'), allow_nan=False) + '\n')

    def finish(self, supervisor):
        if self.enabled:
            self.start_events_if_ready(supervisor)
            self.output.flush()
            os.fsync(self.output.fileno())
            os.fchmod(self.output.fileno(), 0o400)
            self.output.close()
        return {'enabled': self.enabled, 'frames_N': self.frame_n, 'invalid_or_overflow_N': self.invalid,
                'unowned_at_receive_N': self.unowned, 'frontend_coverage': self.counts,
                'first_verified_open_nominations': self.nominations, 'provider_calls': 0}

"""Incrementally detect the frozen two-window BV condition on one native query."""
from collections import deque

BV_REPEAT='bv_repeat25_same_generation'
BV_JOIN='bv_strict_half_or_repeat25'


class RepeatDropOnline:
    def __init__(self, begin, deadline):
        self.begin,self.deadline=begin,deadline
        self.streams={}
        self.retired=False

    def observe(self, frame, arrived, worker_birth, open_original):
        f=frame
        if self.retired or f['frontend']!='eager_bv_phase_continuous':
            return None
        end,start,observed,generation=(f[k] for k in ('end_ns','origin_ns','observed_ns','structure_generation'))
        ref,recent=f['reference_conflicts'],f['recent_conflicts']
        if not (self.begin<=start and end-start>=20*NS and (end-start)%NS==0
                and end>=self.begin+60*NS and end<=observed<=arrived<self.deadline and arrived-observed<NS
                and f['conflicts_total']>=10000 and f['restarts_total']>=1 and generation>0
                and 0<recent and 4*recent<3*ref and max(f['current_level'],f['recent_max_level'])<=5000):
            return None
        birth=worker_birth(f['pid'])
        if birth is None:
            return None
        key=f['pid'],birth,f['context'],start,generation
        if len(self.streams)>=128 and key not in self.streams:
            self.streams={k:v for k,v in self.streams.items() if v and v[-1][0]>=end-60*NS}
            if len(self.streams)>=128:
                return None
        past=self.streams.setdefault(key,deque())
        if past and past[-1][0]>=end:
            return None
        while past and past[0][0]<end-60*NS:
            past.popleft()
        preceding=past[0] if past and past[0][0]<=end-20*NS else None
        past.append((end,ref,recent))
        if preceding is None:
            return None
        at=open_original(arrived)
        if (at is None or not arrived<=at<self.deadline or at-observed>=NS or worker_birth(f['pid'])!=birth):
            return None
        self.retired=True
        return {'event':'ONLINE_BV_REPEAT25_OWNED_NOMINATION','source':f,'worker_birth':birth,
                'query_start_ns':self.begin,'query_deadline_ns':self.deadline,'observed_open_ns':at,
                'remaining_ns':self.deadline-at,'first_end_ns':preceding[0],
                'first_reference_conflicts':preceding[1],'first_recent_conflicts':preceding[2],
                'received_ns':arrived,'provider_calls':0}


"""Inline extension for an authenticated cvc5 eager original. No launch or actuation."""

BV_PHASE = 'eager_bv_phase_continuous'
BV_HORIZONS = (240, 360)
BV_ENTRY_NS = 60*NS
BV_PRIVATE_SCHEMA = 'cvc5_same_root_eager_bv_passive_acquisition_v1'
HALF = 'continuous_bv60'
REPEAT = 'bv_repeat25_same_generation'
UNION = 'bv_strict_half_or_repeat25'


class _ExactPhaseRule:
    def __init__(self, tap, policy, repeat=False):
        self.tap, self.policy, self.repeat = tap, policy, repeat

    def observe(self, frame, *, now_ns, live_worker_birth, open_original_since):
        if frame['frontend'] != BV_PHASE:
            return None
        generation = frame.get('structure_generation')
        if type(generation) is not int or generation <= 0:
            if not self.repeat:
                self.tap.missing_epoch += 1
            return None

        def owned_open(due):
            returned = open_original_since(due)
            checked = self.tap.open_witness(due)
            if returned is not None and checked is not None and returned == checked['root_observation_after_ns']:
                return returned
            return None

        if self.repeat:
            return self.policy.observe(frame,now_ns,live_worker_birth,owned_open)
        return self.policy.observe(frame,now_ns=now_ns,live_worker_birth=live_worker_birth,
                                   open_original_since=owned_open)


class BVComparisonTap(SolverGateTap):
    """Drop-in API0 native_capture tap, with one original and no raw frame-file writer."""

    def __init__(self, observer_enabled=True):
        super().__init__(observer_enabled)
        self.root = self.capture = None
        self.clock = None
        self.elapsed_witness = {}
        self.failed_elapsed_scan = {h:0 for h in BV_HORIZONS}
        self.missing_epoch = 0
        self.root_identity_conflict = False

    def env(self,current):
        out = super().env(current)
        return {**out,'CVC5_STEER_EAGER_PHASE_CONTINUOUS':'1'} if self.enabled else out

    def init(self,supervisor):
        clock = supervisor.job['query_clock']
        begin,end = (clock[k] for k in ('query_start_ns','query_deadline_ns'))
        if self.clock is not None or type(begin) is not int or type(end) is not int or begin<=0 or end-begin!=600*NS:
            raise ValueError('One exact continuous 600-second original clock')
        self.clock = {'query_start_ns':begin,'query_deadline_ns':end}
        self.policies = {HALF:_ExactPhaseRule(self,OnlineNomination(begin,end,earliest_s=60,allow_eager_bv=True)),
                         REPEAT:_ExactPhaseRule(self,RepeatDropOnline(begin,end),repeat=True)}

    def start_events_if_ready(self,supervisor):
        # Override the donor raw-frame writer. The only evidence persisted by
        # the owner is the bounded private projection returned by finish().
        return None

    def write(self,record):
        return None

    def bind_capture(self,supervisor):
        cap = getattr(supervisor,'stdout_capture',None)
        if cap is None or cap.disabled:
            return False
        root = cap.root
        if not isinstance(root,dict) or type(root.get('pid')) is not int or not str(root.get('start_ticks','')).isdigit():
            return False
        if self.root is None:
            self.root = dict(root)
        if self.root != root:
            self.root_identity_conflict = True
            return False
        self.capture = cap
        return not self.root_identity_conflict

    def open_witness(self,due):
        if self.capture is None or self.capture.disabled or self.capture.root!=self.root or self.root_identity_conflict:
            return None
        snap = self.capture.last_negative
        if not isinstance(snap,dict) or snap.get('root_handle')!=self.root:
            return None
        if (snap.get('event')!='negative_complete_stdout_snapshot' or snap.get('clock')!='CLOCK_MONOTONIC'
            or any(snap.get(k)!=v for k,v in self.clock.items())
            or not all(snap.get(k) is True for k in ('owned_root_live_after_scan','root_PID_start_UID_match',
                                                    'complete_prefix_scan','append_only_verified'))
            or snap.get('partial_terminal_candidate') is not False):
            return None
        stamp = tuple(snap.get(k) for k in ('scan_before_ns','read_complete_ns','root_observation_before_ns',
                                            'root_observation_after_ns'))
        if (any(type(n) is not int for n in stamp) or not self.clock['query_start_ns']<=due<=stamp[0]
            or stamp != tuple(sorted(stamp)) or not stamp[-1]<self.clock['query_deadline_ns']
            or stamp[-1]>time.monotonic_ns()):
            return None
        return dict(snap)

    def poll_elapsed(self,now_ns):
        if not self.enabled or self.capture is None or self.capture.disabled or not now_ns<self.clock['query_deadline_ns']:
            return
        begin = self.clock['query_start_ns']
        for horizon in BV_HORIZONS:
            due = begin+horizon*NS
            if horizon in self.elapsed_witness or now_ns<due:
                continue
            self.capture.scan(force=True)
            snap = self.open_witness(now_ns)
            if snap is None:
                self.failed_elapsed_scan[horizon] += 1
                continue
            self.elapsed_witness[horizon] = {'due_elapsed_ns':horizon*NS,
                'actual_open_elapsed_ns':snap['root_observation_after_ns']-begin,'private_root_witness':snap}

    def drain(self,supervisor,currently_owned):
        if self.enabled and self.bind_capture(supervisor):
            super().drain(supervisor,currently_owned)
            self.poll_elapsed(time.monotonic_ns())

    def finish(self,supervisor):
        """Return private scalar witnesses only to the existing owned case writer."""
        begin = self.clock['query_start_ns'] if self.clock is not None else None
        verified = {}
        if begin is not None and not self.root_identity_conflict:
            for key,item in self.nominations.items():
                witness = item['open_stdout_witness']
                verified[key] = {'actual_open_elapsed_ns':item['observed_open_ns']-begin,
                                 'remaining_budget_ns':item['remaining_ns'], 'private_root_witness':witness}
        first = min(verified,key=lambda label:verified[label]['actual_open_elapsed_ns']) if verified else None
        return {'schema':BV_PRIVATE_SCHEMA,'observer_enabled':self.enabled,'clock':self.clock,'root_handle':self.root,
                'native':verified,'union_source':first,
                'elapsed':{str(h):r for h,r in self.elapsed_witness.items()} if not self.root_identity_conflict else {},
                'owned_phase_windows_N':self.counts.get(BV_PHASE,{}).get('owned_frames_N',0),
                'malformed_or_overflow_N':self.invalid,'unowned_frames_N':self.unowned,
                'phase_policy_epoch_rejections_N':self.missing_epoch,
                'elapsed_scan_unknown_N':{str(h):n for h,n in self.failed_elapsed_scan.items()},
                'root_identity_conflict':self.root_identity_conflict,'raw_frames_retained':False,
                'provider_calls':0,'solver_actions':0}


def finalize_private(tap_report,terminal=None,certified_coverage=None):
    """Compute policy fields inside custody from independent typed original closure/coverage."""
    if tap_report['schema']!=BV_PRIVATE_SCHEMA or tap_report['provider_calls'] or tap_report['solver_actions']:
        raise ValueError('Only the private no-action BV source')
    known_before = None
    if terminal is not None:
        established_root = tap_report['root_handle']
        verified = terminal['root_handle']
        if (terminal['clock']!=tap_report['clock'] or terminal['closure_verified'] is not True
            or not isinstance(verified,dict) or type(verified.get('pid')) is not int
            or not str(verified.get('start_ticks','')).isdigit()
            or (established_root is not None and verified!=established_root)
            or tap_report['root_identity_conflict']):
            raise ValueError('No cross-root classification or unverified early closure')
        if terminal['state']=='SOLVED' and terminal['verdict'] in ('sat','unsat'):
            known_before = terminal['solve_upper_ns']
            if type(known_before) is not int or not 0<known_before<=600*NS:
                raise ValueError('Bounded certified native terminal')
        # Trim impossible late evidence only by rejecting it. Do not silently repair the root.
        if known_before is not None and any(r['actual_open_elapsed_ns']>=known_before for kind in ('native','elapsed')
                                            for r in tap_report[kind].values()):
            raise ValueError('Live proof cannot postdate verified native closure')
    coverage = {str(h):False for h in BV_HORIZONS}
    if certified_coverage is not None:
        if (certified_coverage['clock']!=tap_report['clock'] or certified_coverage['root_handle']!=tap_report['root_handle']
            or certified_coverage['complete_producer_receiver_chain'] is not True
            or tap_report['owned_phase_windows_N']<=0 or tap_report['root_identity_conflict']
            or tap_report['unowned_frames_N'] or tap_report['malformed_or_overflow_N']):
            raise ValueError('No exhaustive absence proof without independent current-root collection authority')
        coverage = dict(certified_coverage['complete_by_horizon'])
        if (set(coverage)!=set(str(h) for h in BV_HORIZONS) or any(type(v) is not bool for v in coverage.values())
            or coverage['360'] and not coverage['240']):
            raise ValueError('Require exact consistent per-horizon native collector coverage')
    if known_before is not None and known_before<=BV_ENTRY_NS:
        coverage = {str(h):True for h in BV_HORIZONS}
    observed = {}
    for label in (HALF,REPEAT,UNION):
        key = tap_report['union_source'] if label==UNION else label
        alarm = tap_report['native'].get(key)
        tick = alarm['actual_open_elapsed_ns'] if alarm is not None else None
        # A valid late nomination stays available as a private fact but the strict
        # 240/360 E2 API admits only actual nominations by its last cutoff.
        observed[label] = {'nomination_ns':tick if tick is not None and tick<=360*NS else None,
                           'observer_complete':coverage['360'],'observer_complete_by_horizon':dict(coverage)}
    timers = {}
    for h in BV_HORIZONS:
        witnessed = tap_report['elapsed'].get(str(h))
        if witnessed is not None:
            timers[str(h)] = {'state':'ACTUAL_FRESH_ROOT_OPEN','actual_open_elapsed_ns':witnessed['actual_open_elapsed_ns']}
        elif known_before is not None and known_before<=h*NS:
            timers[str(h)] = {'state':'VERIFIED_ORIGINAL_CLOSED_BEFORE_DUE','actual_open_elapsed_ns':None}
        else:
            timers[str(h)] = {'state':'UNKNOWN_ROOT_AT_TIMER','actual_open_elapsed_ns':None}
    return {'private_native_policies':observed,'private_elapsed_landmark_controls':timers,'no_actual_outcome_export':True}


def install_bv_capture(phase, make_popen, original_process_read):
    """Use existing launch, 600s root stdout journal, leases and cleanup."""
    current_run = phase.run_case
    base_environment = phase.environment
    base_supervisor = phase.diagnostic_supervisor
    base_subprocess = phase.subprocess

    def run_case(case, folder, plan_ref, scope, fixed, modules, tool):
        if case['paper_arm'] not in {'OFF', 'PAPER_GATE_API0'}:
            raise ValueError('Only frozen matched API0 roles')
        tap = BVComparisonTap(case['paper_arm'] == 'PAPER_GATE_API0')
        tap.read_owned = original_process_read

        def environment(*args):
            return tap.env(base_environment(*args))

        def supervisor(base):
            class LivePaperWitness(base_supervisor(base)):
                def __init__(self, job, directory):
                    super().__init__(job, directory)
                    if tap.enabled:
                        tap.init(self)

                def discover(self):
                    entries = super().discover()
                    tap.drain(self, entries)
                    return entries

                def cleanup(self):
                    record = super().cleanup()
                    record['paper_live_gate'] = tap.finish(self)
                    return record
            return LivePaperWitness

        phase.environment = environment
        phase.diagnostic_supervisor = supervisor
        phase.subprocess = make_popen(tap)
        try:
            return current_run(case, folder, plan_ref, scope, fixed, modules, tool)
        finally:
            phase.environment = base_environment
            phase.diagnostic_supervisor = base_supervisor
            phase.subprocess = base_subprocess
            tap.close()

    phase.run_case = run_case

def _build_owned_bv_phase_ack_tap():
    from dataclasses import dataclass, field
    from hashlib import sha256
    import json
    import time
    from types import SimpleNamespace

    native = SimpleNamespace(BVComparisonTap=BVComparisonTap,
                             HALF=HALF, REPEAT=REPEAT, BV_PHASE=BV_PHASE,
                             BV_HORIZONS=BV_HORIZONS, NS=NS, qualifies=qualifies)

    RULES = (native.HALF, native.REPEAT)
    TAGS = ('coverage_stream', 'coverage_seq')


    def packet_digest(frame):
        body = json.dumps(frame, sort_keys=True, separators=(',', ':')).encode('ascii')
        return sha256(body).hexdigest()


    @dataclass
    class _Evaluation:
        frame: dict
        received_ns: int
        key: tuple = None
        rejection: str = None
        evaluated_ns: dict = field(default_factory=dict)


    class _AcknowledgedRule:
        def __init__(self, tap, label, rule):
            self.tap, self.label, self.rule = tap, label, rule

        def observe(self, frame, *, now_ns, live_worker_birth, open_original_since):
            if frame['frontend'] != native.BV_PHASE:
                return None
            evaluation = self.tap.prepare_evaluation(frame, now_ns, live_worker_birth)
            if evaluation.rejection:
                if evaluation.rejection == 'missing_epoch' and self.label == native.HALF:
                    self.tap.missing_epoch += 1
                return None
            underlying = self.rule.policy
            if getattr(underlying, 'claimed', False) or getattr(underlying, 'retired', False):
                return None
            failed = False

            def own_birth(pid):
                nonlocal failed
                birth = live_worker_birth(pid)
                if str(birth) != str(self.tap.root['start_ticks']):
                    failed = True
                    return None
                return birth

            def opened(due):
                nonlocal failed
                result = open_original_since(due)
                verified = self.tap.open_witness(due)
                if (result is None or verified is None or result != verified['root_observation_after_ns']
                    or not now_ns <= result < self.tap.clock['query_deadline_ns']
                    or not frame['observed_ns'] <= result < frame['observed_ns'] + native.NS):
                    failed = True
                    return None
                return result

            claim = self.rule.observe(frame, now_ns=now_ns, live_worker_birth=own_birth, open_original_since=opened)
            completed = time.monotonic_ns()
            if (own_birth(frame['pid']) is not None and not failed
                and now_ns <= completed < self.tap.clock['query_deadline_ns']
                and completed < frame['observed_ns'] + native.NS):
                evaluation.evaluated_ns[self.label] = completed
            return claim


    class OwnedPhaseAckTap(native.BVComparisonTap):
        """Accept an independent ancestry decision for the exact received root.

        admit_owned_root(root, received_ns) must certify the exact live launch
        identity. Producer inventory and cutoff completeness are outside this tap.
        A phase acknowledgment means a rule evaluated that frame in time.
        """

        def __init__(self, *, admit_owned_root):
            if not callable(admit_owned_root):
                raise TypeError('Exact original ownership verifier required')
            super().__init__(True)
            self.admit_owned_root = admit_owned_root
            self._pending = None
            self._records = {}
            self._rejections = {}
            self._legacy_n = 0

        def init(self, supervisor):
            clock = supervisor.job['query_clock']
            if clock != {'clock': 'CLOCK_MONOTONIC', 'query_start_ns': clock.get('query_start_ns'),
                         'query_deadline_ns': clock.get('query_deadline_ns'), 'query_budget_ns': 600 * native.NS}:
                raise ValueError('Bind exact original monotonic job clock')
            super().init(supervisor)
            self.policies = {label: _AcknowledgedRule(self, label, rule) for label, rule in self.policies.items()}

        def prepare_evaluation(self, frame, arrived, live_worker_birth):
            if self._pending is not None and self._pending.frame is frame:
                return self._pending
            item = self._pending = _Evaluation(frame, arrived)
            tick = frame['observed_ns']
            origin, end = frame['origin_ns'], frame['end_ns']
            if any(type(frame.get(tag)) is not int or frame[tag] <= 0 for tag in TAGS):
                item.rejection = 'missing_or_bad_phase_serial'
                return item
            item.key = (frame['pid'], frame['context'], frame['coverage_stream']), frame['coverage_seq']
            if item.key in self._records:
                item.rejection = 'duplicate_phase_serial'
            elif type(frame.get('structure_generation')) is not int or frame['structure_generation'] <= 0:
                item.rejection = 'missing_epoch'
            elif (not self.clock['query_start_ns'] <= origin <= end <= tick <= arrived
                  or end - origin < 20 * native.NS or (end - origin) % native.NS
                  or tick - end >= native.NS or tick >= self.clock['query_deadline_ns']
                  or frame['reference_conflicts'] + frame['recent_conflicts'] > frame['conflicts_total']
                  or native.qualifies(frame, 2) is not frame['eligible']):
                item.rejection = 'inconsistent_phase_frame'
            elif arrived >= self.clock['query_deadline_ns'] or arrived - tick >= native.NS:
                item.rejection = 'stale_phase_frame'
            else:
                root = {**self.root, 'start_ticks': str(self.root['start_ticks'])}
                if (frame['pid'] != root['pid'] or str(live_worker_birth(frame['pid'])) != root['start_ticks']
                    or self.admit_owned_root(root, arrived) is not True):
                    item.rejection = 'unverified_exact_original'
            return item

        def write(self, record):
            frame = record['frame']
            if frame['frontend'] == 'eager_bv':
                if any(tag in frame for tag in TAGS):
                    raise ValueError('Legacy evidence cannot claim a phase stream')
                self._legacy_n += 1
                return
            if frame['frontend'] != native.BV_PHASE:
                raise ValueError('Unexpected authenticated frontend on the direct eager route')

            item, self._pending = self._pending, None
            if item is None or item.frame is not frame or item.received_ns != record['received_ns']:
                raise ValueError('Phase packet did not traverse the existing owned policy loop')
            if item.rejection:
                self._rejections[item.rejection] = self._rejections.get(item.rejection, 0) + 1
            if item.key is None or item.key in self._records:
                return
            self._records[item.key] = item

        def coverage_input(self, horizon_s, *, policy=None):
            """Return private packet and ack inputs without declaring negative coverage."""
            if type(horizon_s) is not int or horizon_s not in native.BV_HORIZONS:
                raise ValueError('Unknown frozen BV cutoff')
            if policy is not None and policy not in RULES:
                raise ValueError('Unknown exact BV policy')
            required = RULES if policy is None else (policy,)
            due = self.clock['query_start_ns'] + horizon_s * native.NS
            prefix = {key: record for key, record in self._records.items() if record.frame['observed_ns'] <= due}
            acknowledgments = {}
            for key, item in prefix.items():
                if all(item.evaluated_ns.get(label, due + 1) <= due for label in required):
                    acknowledgments[key] = packet_digest(item.frame)
            return {
                'clock': dict(self.clock), 'root_handle': dict(self.root) if self.root is not None else None,
                'horizon_s': horizon_s, 'required_policies': required,
                'frames': [dict(item.frame) for item in prefix.values()],
                'acknowledgments': acknowledgments,
                'legacy_frames_N': self._legacy_n,
                'invalid_or_overflow_N': self.invalid, 'unowned_frames_N': self.unowned,
                'phase_rejections': dict(self._rejections),
                'root_identity_conflict': self.root_identity_conflict,
                'requires_external_producer_and_ownership_certificate': True,
            }

    return OwnedPhaseAckTap

OwnedPhaseAckTap = _build_owned_bv_phase_ack_tap()
