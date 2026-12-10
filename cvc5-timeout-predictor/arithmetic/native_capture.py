"""Capture paper-gate evidence inside the existing same-clock native owner loop."""

import json
import os
import time

from .live_nomination import NS, OnlineNomination, channel, recv_frame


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


def install_capture(phase, make_popen, original_process_read):
    """Use existing launch, 600s root stdout journal, leases and cleanup."""
    current_run = phase.run_case
    base_environment = phase.environment
    base_supervisor = phase.diagnostic_supervisor
    base_subprocess = phase.subprocess

    def run_case(case, folder, plan_ref, scope, fixed, modules, tool):
        if case['paper_arm'] not in {'OFF', 'PAPER_GATE_API0'}:
            raise ValueError('Only frozen matched API0 roles')
        tap = SolverGateTap(case['paper_arm'] == 'PAPER_GATE_API0')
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
