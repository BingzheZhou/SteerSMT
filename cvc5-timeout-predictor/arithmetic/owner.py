"""Single-query passive owner adapted from the measured native controller."""

import json
import os
from pathlib import Path
import signal
import subprocess
import time

from . import native
from .donor_witness import Grace, established_open, require, validate_terminal
from .live_nomination import OnlineNomination
from .local_deadline_capture import after_deadline_unknown, with_deadline_witness
from .native_capture import SolverGateTap
from .stdout_capture import query_clock


NS = 10**9
LOAD_INTERVAL = 4
FLAGS = ('-L', 'smt2.6', '--no-incremental', '--no-type-checking', '--no-interactive', '--fp-exp',
         '--use-portfolio', '--portfolio-jobs=16', '--tlimit-per=600000')


class Half60Tap(SolverGateTap):
    def init(self, supervisor):
        clock = supervisor.job['query_clock']
        self.policies = {
            'paper_half60': OnlineNomination(clock['query_start_ns'], clock['query_deadline_ns'],
                                             divisor=2, earliest_s=60)
        }


def save(path, value, *, before_link=None):
    """Publish a complete file once, optionally rechecking admission after staging."""
    content = (json.dumps(value, sort_keys=True, allow_nan=False) + '\n').encode()
    temporary = path.with_name('.' + path.name + '.pending')
    with temporary.open('xb') as stream:
        try:
            stream.write(content)
            stream.flush()
            os.fchmod(stream.fileno(), 0o400)
            if before_link is not None and not before_link():
                return
            os.link(temporary, path)
        finally:
            temporary.unlink()


def may_publish(capture, cutoff):
    begin = time.monotonic_ns()
    if begin > cutoff:
        return False
    capture.scan(force=True)
    return (established_open(capture, capture.last_negative, begin, cutoff) is not None
            and time.monotonic_ns() <= cutoff)


def cpu_snapshot():
    fields = tuple(map(int, Path('/proc/stat').read_text().splitlines()[0].split()[1:9]))
    require(len(fields) == 8, 'Aggregate Linux CPU counters')
    return sum(fields), fields[3] + fields[4]


def busy(previous, current):
    delta = current[0] - previous[0]
    idle = current[1] - previous[1]
    require(0 <= idle <= delta and delta > 0, 'Monotonic CPU counters')
    return 100 * (1 - idle / delta)

def run_one(folder, row, source, settings, prefix, required_maps, profile_sha, cpus, Forecast, select, load_max):
    clock = query_clock(600)
    origin = clock['query_start_ns']
    job = {'job_id': 'cvc5-timeout-' + row['id'], 'actual_cpu_ids': list(cpus), 'memory_max': '32G',
           'memory_poll_s': .10, 'resource_mode': 'native_soft', 'query_clock': clock,
           'timeout_s': 600, 'inference_clock_capture_v1': True, 'host_profile_sha256': profile_sha}
    tap = Half60Tap(True)
    tap.read_owned = native.owned_process

    class Supervisor(native.NativeSupervisor):
        def __init__(self):
            super().__init__(job, folder)
            tap.init(self)
            self.forecast = self.grace_paper = self.grace_score = self.timer = None
            self.checked_maps = None
            self.selection = None
            self.load_last = (time.monotonic_ns(), cpu_snapshot())
            self.loads = []
            self.high_load = 0

        def discover(self):
            current = super().discover()
            capture = getattr(self, 'stdout_capture', None)
            if (capture is None or capture.disabled or not capture.root
                    or self.proc.returncode is not None or capture.pid not in current):
                return current
            if self.checked_maps is None:
                try:
                    mappings = {line.split(None, 5)[5].strip() for line in
                                Path('/proc/%d/maps' % capture.pid).read_text().splitlines()
                                if len(line.split(None, 5)) == 6}
                except FileNotFoundError:
                    return current
                if not required_maps <= mappings:
                    return current
                self.checked_maps = {'paths': sorted(required_maps), 'verified_ns': time.monotonic_ns(),
                                     'root_handle': capture.root}
                self.forecast = Forecast(folder, capture)
                self.grace_paper = Grace(capture, established_open)
                self.grace_score = Grace(capture, established_open)

            tap.drain(self, current)
            self.forecast.scan(capture.last_negative)
            paper = tap.nominations.get('paper_half60')
            if paper is not None and paper['observed_open_ns'] - origin <= 360 * NS:
                self.grace_paper.schedule({'confirmed_high_elapsed_ns': paper['observed_open_ns'] - origin})
            self.grace_score.schedule(self.forecast.nomination)
            now = time.monotonic_ns()
            timer_due = origin + 239 * NS
            if (self.grace_paper.need_scan(now) or self.grace_score.need_scan(now)
                    or (self.timer is None and timer_due <= now <= timer_due + NS)):
                capture.scan(force=True)
            for arm in (self.grace_paper, self.grace_score):
                arm.accept(capture.last_negative)
            if self.timer is None:
                self.timer = established_open(capture, capture.last_negative, timer_due, timer_due + NS)
            if self.selection is None:
                alert = select(self.forecast, self.grace_score, self.timer)
                if alert is not None:
                    self.selection = alert
                    cutoff = origin + 240 * NS
                    save(folder / 'nomination.json', {
                        'schema': 'steersmt_arithmetic_nomination_v1', 'input_sha256': row['id'],
                        'logic': row['logic'], 'family': row['family'], 'state': 'SELECTED',
                        'horizon_s': 240, **alert, 'expires_monotonic_ns': cutoff, 'root': capture.root,
                        'provider_calls': 0, 'solver_actions': 0,
                    }, before_link=lambda: may_publish(capture, cutoff))
            return current

        def sample(self):
            now = time.monotonic_ns()
            previous_ns, previous = self.load_last
            if now - previous_ns >= LOAD_INTERVAL * NS:
                current = cpu_snapshot()
                percent = busy(previous, current)
                self.loads.append({'observed_ns': now, 'system_busy_pct': percent})
                self.load_last = (now, current)
                self.high_load = self.high_load + 1 if percent > load_max else 0
                if self.high_load >= 2:
                    return 'HOST_LOAD_CENSORED', 'Two sustained host CPU observations above limit'
            return super().sample()

    supervisor = Supervisor()
    env = tap.env(dict(settings, STEERSMT_RUN_START_NS=str(origin),
                       CVC5_STEER_INPUT_LOGIC=row['logic'], CVC5_STEER_RISK_HOST_PROFILE_SHA256=profile_sha))
    argv = ['/usr/bin/nice', '-n', '19'] + prefix + list(FLAGS) + [str(source)]
    job_record = {'case': row, 'job': job, 'worker_handle': supervisor.worker,
                  'native_argv': argv, 'environment': env, 'provider_calls': 0}
    save(folder / 'job.json', job_record)
    native_capture = native.StdoutCapture
    native.StdoutCapture = with_deadline_witness(native_capture)
    proc, start, outcome, detail = None, None, 'INFRA_ERROR', None

    def interrupted(_signum, _frame):
        raise InterruptedError('Owned public cvc5 run interrupted')

    previous_signals = {sig: signal.signal(sig, interrupted) for sig in (signal.SIGINT, signal.SIGTERM)}
    try:
        flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_APPEND | os.O_CLOEXEC
        with os.fdopen(os.open(folder / 'stdout.txt', flags, 0o600), 'wb') as out, \
                (folder / 'stderr.txt').open('xb') as err:
            proc = subprocess.Popen(argv, stdin=subprocess.DEVNULL, stdout=out, stderr=err, env=env,
                                    start_new_session=True, preexec_fn=supervisor.child_limits,
                                    pass_fds=tap.pass_fds(()))
            supervisor.proc = proc
            tap.sender.close()
            birth = native.process(proc.pid)
            require(birth is not None, 'Registered root birth')
            start = {'case_id': row['id'], 'pid': birth['pid'], 'start_ticks': birth['start_ticks'],
                     'start_ns': origin}
            save(folder / 'start.json', start)
            outcome, detail, _ = supervisor.wait(proc, origin / NS, query_clock_capture=clock,
                                                 stdout_writer_fd=os.dup(out.fileno()))
    finally:
        for sig in previous_signals:
            signal.signal(sig, signal.SIG_IGN)
        try:
            # Finalization must never propose or validate a new selection.
            capture = getattr(supervisor, 'stdout_capture', None)
            supervisor.stdout_capture = None
            metrics = supervisor.cleanup()
            state = tap.finish(supervisor)
            if capture is not None:
                try:
                    metrics['stdout_capture'] = capture.finish()
                finally:
                    os.close(capture.writer_fd)
            done = {'case_id': row['id'], 'outcome': outcome, 'query_clock': clock, 'provider_calls': 0,
                    'native_error_present': detail is not None, 'metrics': metrics,
                    'returncode': None if proc is None else proc.returncode,
                    'native_decision_observed_ns': getattr(supervisor, 'decision_observed_ns', None)}
            save(folder / 'done.json', done)
        finally:
            if supervisor.forecast is not None:
                supervisor.forecast.finish()
            native.StdoutCapture = native_capture
            tap.close()
            for sig, handler in previous_signals.items():
                signal.signal(sig, handler)

    manifest = json.loads((folder / 'native_processes.json').read_bytes())
    terminal = validate_terminal(job_record, start, done, manifest)
    terminal = after_deadline_unknown(job_record, done, terminal)
    observe = {'case': row, 'terminal': terminal, 'source_binding': supervisor.checked_maps, 'paper': state,
               'half60_selection': None if supervisor.grace_paper is None else supervisor.grace_paper.result,
               'v6_selection': None if supervisor.grace_score is None else supervisor.grace_score.result,
               'timer239_selection': supervisor.timer, 'host_load': supervisor.loads,
               'v6': None if supervisor.forecast is None else supervisor.forecast.report(),
               'nomination': supervisor.selection,
               'provider_calls': 0, 'solver_actions': 0}
    save(folder / 'observation.json', observe)
    return observe
