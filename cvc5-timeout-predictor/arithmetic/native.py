"""Affinity/subreaper accounting and verified dedicated-unit memory supervision.

Production units also verify their cgroup v2 hard cap and observe OOM events.
RLIMIT_AS is per process; the separate process-tree PSS watchdog remains a
polling soft limit, and its sampled peak is not the cgroup memory peak.
"""
import ctypes
import json
import os
from pathlib import Path
import resource
import signal
import time

from .cgroup_memory import MemoryGuard
from .root_liveness import RootLivenessJournal
from .stdout_capture import StdoutCapture, owned_process


def process(pid):
    try:
        fields = (Path('/proc')/str(pid)/'stat').read_text().split(') ', 1)[1].split()
        return {'pid': pid, 'start_ticks': fields[19], 'state': fields[0]}
    except (OSError, IndexError):
        return None


def children(pid):
    result = set()
    try:
        # A process may fork from a non-leader thread.
        for task in (Path('/proc')/str(pid)/'task').iterdir():
            try:
                result.update(int(x) for x in (task/'children').read_text().split())
            except OSError:
                pass
    except OSError:
        pass
    return result


def alive(record):
    now = process(record['pid'])
    return now is not None and now['start_ticks'] == record['start_ticks']


def signal_record(record, sig):
    if alive(record):
        try:
            os.kill(record['pid'], sig)
        except ProcessLookupError:
            pass


def bytes_limit(value):
    text = str(value).upper()
    return int(text[:-1])*1024**('KMGT'.index(text[-1])+1) if text[-1] in 'KMGT' else int(text)


def usage():
    own = resource.getrusage(resource.RUSAGE_SELF)
    child = resource.getrusage(resource.RUSAGE_CHILDREN)
    return own, child


class NativeSupervisor:
    def __init__(self, job, directory):
        self.job = job
        self.directory = Path(directory)
        self.proc = None
        self.worker = process(os.getpid())
        self.known = {}
        self.last_manifest = None
        self.limit = bytes_limit(job.get('memory_max', '16G'))
        self.cpus = set(job['actual_cpu_ids'])
        self.interval = float(job.get('memory_poll_s', 0.1))
        if not 0.01 <= self.interval <= 1:
            raise ValueError('memory_poll_s must be between 0.01 and 1 second')
        library = ctypes.CDLL(None, use_errno=True)
        if library.prctl(36, 1, 0, 0, 0) != 0:  # PR_SET_CHILD_SUBREAPER
            raise OSError(ctypes.get_errno(), 'PR_SET_CHILD_SUBREAPER failed')
        os.sched_setaffinity(0, self.cpus)
        if set(os.sched_getaffinity(0)) != self.cpus:
            raise RuntimeError('Worker affinity did not take effect')
        self.before = usage()
        self.peak_pss = self.peak_rss = 0
        self.missing_pss_samples = 0
        self.reaped = 0
        self.affinity_samples = 0
        self.affinity_verified_threads = set()
        self.peak_observed_descendants = 0
        self.cleanup_complete = False
        self.memory_guard = None
        self.worker_oom_score_adj = None
        if job.get('resource_mode') == 'hard_cgroup':
            # Production systemd attempts must verify their actual dedicated cap.
            self.memory_guard = MemoryGuard(job['unit_name'], self.limit, self.directory)
            adj = Path('/proc/self/oom_score_adj')
            try:
                adj.write_text('0')
            except PermissionError:
                # A user manager may impose a privileged lower bound. Record
                # the actual value; never claim that an ignored property held.
                pass
            self.worker_oom_score_adj = int(adj.read_text().strip())
            if not 0 <= self.worker_oom_score_adj < 1000:
                raise RuntimeError('The worker OOM preference must be below solver children')
        self.enforcement = {
            'backend': 'native', 'cpu_policy': 'sixteen-core inherited affinity; descendant affinities checked',
            'effective_cpu_ids': sorted(self.cpus), 'memory_policy': 'sampled process-tree PSS watchdog plus per-process RLIMIT_AS',
            'memory_limit_bytes': self.limit, 'memory_poll_s': self.interval,
            'memory_is_cgroup_hard_limit': False, 'subreaper': True,
        }
        if self.memory_guard:
            self.enforcement.update(memory_is_cgroup_hard_limit=True,
                memory_policy='verified dedicated cgroup hard cap plus sampled PSS and per-process RLIMIT_AS',
                memory_cgroup_path=str(self.memory_guard.path), memory_cgroup_version=self.memory_guard.version, oom_policy='continue',
                worker_oom_score_adj=self.worker_oom_score_adj, solver_oom_score_adj=1000)

    def child_limits(self):
        resource.setrlimit(resource.RLIMIT_AS, (self.limit, self.limit))
        # An OOM must preferentially kill solver children, leaving the subreaper
        # able to stop the remaining tree and persist complete accounting.
        Path('/proc/self/oom_score_adj').write_text('1000')
        if Path('/proc/self/oom_score_adj').read_text().strip() != '1000':
            raise RuntimeError('Solver child OOM preference did not take effect')

    def discover(self):
        todo = list(children(os.getpid()))
        todo.extend(pid for pid, record in self.known.items() if alive(record))
        seen = set()
        while todo:
            pid = todo.pop()
            if pid in seen or pid == os.getpid():
                continue
            seen.add(pid)
            record = process(pid)
            if record is None:
                continue
            self.known[pid] = record
            todo.extend(children(pid))
        current = {pid: record for pid, record in self.known.items() if alive(record)}
        manifest = {'worker': self.worker, 'descendants': list(current.values())}
        if manifest != self.last_manifest:
            path = self.directory/'native_processes.json'
            temporary = path.with_suffix('.tmp')
            temporary.write_text(json.dumps(manifest))
            os.replace(temporary, path)
            self.last_manifest = manifest
        return current

    def reap(self):
        while True:
            try:
                pid, status, _rusage = os.wait4(-1, os.WNOHANG)
            except ChildProcessError:
                break
            if pid == 0:
                break
            self.reaped += 1
            if self.proc is not None and pid == self.proc.pid:
                self.proc.returncode = (-os.WTERMSIG(status) if os.WIFSIGNALED(status)
                                        else os.WEXITSTATUS(status))
                journal = getattr(self, 'root_liveness', None)
                if journal is not None:
                    journal.reaped(self.proc.returncode)

    def sample(self):
        current = self.discover()
        pss = rss = 0
        self.peak_observed_descendants = max(self.peak_observed_descendants, len(current))
        for pid, record in current.items():
            if not alive(record):
                continue
            try:
                for task in (Path('/proc')/str(pid)/'task').iterdir():
                    observed_affinity = set(os.sched_getaffinity(int(task.name)))
                    self.affinity_samples += 1
                    self.affinity_verified_threads.add((pid, record['start_ticks'], int(task.name)))
                    if not observed_affinity.issubset(self.cpus):
                        return 'INFRA_ERROR', 'A solver thread changed affinity outside the assigned CPU pool'
                fields = {}
                for line in (Path('/proc')/str(pid)/'smaps_rollup').read_text().splitlines():
                    if line.startswith(('Pss:', 'Rss:')):
                        key, value, _unit = line.split()
                        fields[key] = int(value)*1024
                pss += fields.get('Pss:', 0)
                rss += fields.get('Rss:', 0)
            except (OSError, ProcessLookupError):
                still = process(pid)
                if still and still['start_ticks'] == record['start_ticks'] and still['state'] != 'Z':
                    self.missing_pss_samples += 1
        self.peak_pss, self.peak_rss = max(self.peak_pss, pss), max(self.peak_rss, rss)
        if pss > self.limit:
            return 'MEMOUT', 'Sampled process-tree PSS exceeded the configured soft limit'
        return None, None

    def wait(self, proc, started, *, query_clock_capture=None, stdout_writer_fd=None):
        self.proc = proc
        self.clock_capture = query_clock_capture
        self.decision_observed_ns = None
        if query_clock_capture is not None:
            if self.job.get('inference_clock_capture_v1') is not True:
                raise ValueError('Explicit clock/capture mode required')
            self.stdout_capture = StdoutCapture(self.job, self.directory, proc.pid,
                stdout_writer_fd, query_clock_capture, reader=owned_process)
        if self.job.get('collection_role') in ('shadow_probe210', 'shadow_probe600'):
            self.root_liveness = RootLivenessJournal(self.job, self.directory, proc.pid)
            self.root_liveness.observe()
        deadline = started+self.job['timeout_s']
        next_sample = 0
        while True:
            self.reap()
            now_ns = time.monotonic_ns() if query_clock_capture is not None else None
            now = now_ns/1e9 if now_ns is not None else time.monotonic()
            self.decision_observed_ns = now_ns
            # Check before accepting even a just-finished solver verdict. A
            # branch killed at the hard cap invalidates this attempt's solve.
            if self.memory_guard and self.memory_guard.check():
                return 'MEMOUT', 'Dedicated memory cgroup recorded an OOM kill', now
            if ((now_ns >= query_clock_capture['query_deadline_ns'])
                    if query_clock_capture is not None else now >= deadline):
                if query_clock_capture is not None:
                    # A complete scan AFTER the actual deadline can witness
                    # no terminal line at 600s; first_seen alone cannot.
                    self.stdout_capture.scan(force=True)
                return 'TIMEOUT', None, now
            if proc.returncode is not None:
                if query_clock_capture is not None:
                    self.stdout_capture.scan(force=True)
                return 'COMPLETED', None, now
            if now >= next_sample:
                journal = getattr(self, 'root_liveness', None)
                if journal is not None:
                    journal.observe()
                if query_clock_capture is not None:
                    self.stdout_capture.scan()
                status, error = self.sample()
                if status:
                    return status, error, time.monotonic()
                next_sample = time.monotonic()+self.interval
            time.sleep(max(0, min(0.01, deadline-time.monotonic())))

    def cleanup(self):
        # Ordinary groups are killed first, then every tracked/adopted descendant.
        if self.proc is not None:
            try:
                os.killpg(self.proc.pid, signal.SIGTERM)
            except ProcessLookupError:
                pass
        for record in self.discover().values():
            signal_record(record, signal.SIGTERM)
        deadline = time.monotonic()+5
        while time.monotonic() < deadline:
            self.reap()
            current = self.discover()
            if not current and not children(os.getpid()):
                self.cleanup_complete = True
                break
            for record in current.values():
                signal_record(record, signal.SIGKILL)
            time.sleep(0.02)
        self.reap()
        # The final wait4 may reap the last descendants after the loop deadline.
        # Recheck both tracked identities and newly adopted children before
        # declaring accounting incomplete; real survivors still fail cleanup.
        if not self.cleanup_complete:
            current = self.discover()
            self.cleanup_complete = not current and not children(os.getpid())
        own, child = usage()
        before_own, before_child = self.before
        child_user, child_system = child.ru_utime-before_child.ru_utime, child.ru_stime-before_child.ru_stime
        own_user, own_system = own.ru_utime-before_own.ru_utime, own.ru_stime-before_own.ru_stime
        result = {
            'cpu_usage_nsec': round((child_user+child_system+own_user+own_system)*1e9),
            'cpu_child_user_s': child_user, 'cpu_child_system_s': child_system,
            'cpu_worker_user_s': own_user, 'cpu_worker_system_s': own_system,
            'cpu_solver_s': child_user+child_system,
            'cpu_accounting_source': 'getrusage_reaped_children_plus_worker_delta',
            'memory_peak_pss_bytes': self.peak_pss, 'memory_peak_rss_bytes': self.peak_rss,
            'memory_peak_bytes': self.peak_pss, 'memory_peak_source': 'sampled_process_tree_pss',
            'memory_missing_pss_samples': self.missing_pss_samples,
            'children_reaped': self.reaped, 'cleanup_complete': self.cleanup_complete,
            'affinity_thread_samples': self.affinity_samples,
            'affinity_unique_threads_observed': len(self.affinity_verified_threads),
            'peak_observed_descendants': self.peak_observed_descendants,
            'worker_effective_cpu_ids': sorted(os.sched_getaffinity(0)),
            'affinity_scope': 'worker inherited by solver and descendants; every sampled thread checked',
        }
        if self.memory_guard:
            try:
                self.memory_guard.check()
                self.memory_guard.persist()
                result['memory_cgroup'] = self.memory_guard.evidence()
            except (OSError, ValueError, RuntimeError) as exc:
                result['memory_guard_error'] = str(exc)
        journal = getattr(self, 'root_liveness', None)
        if journal is not None:
            result['root_liveness'] = journal.finish()
        return result


def emergency_cleanup(directory):
    """Controller fallback after a worker crash; never signal a reused PID."""
    path = Path(directory)/'native_processes.json'
    if not path.exists():
        return
    manifest = json.loads(path.read_text())
    known = {item['pid']: item for item in manifest.get('descendants', [])}
    worker = manifest.get('worker')
    # Let a live subreaper finish its normal measured cleanup first.
    if worker and alive(worker):
        signal_record(worker, signal.SIGTERM)
        until = time.monotonic()+6
        while alive(worker) and time.monotonic() < until:
            time.sleep(0.05)
    if path.exists():
        manifest = json.loads(path.read_text())
        known.update((item['pid'], item) for item in manifest.get('descendants', []))
    if worker and alive(worker):
        known[worker['pid']] = worker
    for _ in range(50):
        for pid, record in list(known.items()):
            if alive(record):
                for child_pid in children(pid):
                    child = process(child_pid)
                    if child is not None:
                        known[child_pid] = child
        live = [item for item in known.values() if alive(item)]
        if not live:
            return
        for item in live:
            signal_record(item, signal.SIGKILL)
        time.sleep(0.02)
