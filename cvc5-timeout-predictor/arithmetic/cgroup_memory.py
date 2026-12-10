"""Observe verified dedicated v1/v2 memory limits, preserving OOM evidence."""
import json
import os
from pathlib import Path
import time
from .resources import actual_limits


class MemoryGuard:
    def __init__(self, unit_name, expected_limit, directory,
                 membership=Path('/proc/self/cgroup'), root=Path('/sys/fs/cgroup')):
        self.resources = actual_limits(unit_name, sorted(os.sched_getaffinity(0)),
                                       expected_limit, membership, root)
        self.version = self.resources['cgroup_version']
        self.path = Path(self.resources['memory_cgroup_path'])
        self.output = Path(directory)/'memory_cgroup.json'
        self.limit = expected_limit
        self.initial = self.read_events()
        if self.initial['oom_kill'] != 0:
            raise RuntimeError('A fresh attempt requires zero previous OOM kills')
        self.latest = dict(self.initial)
        self.first_detection_ns = None
        self.persist()

    def read_events(self):
        filename = 'memory.events' if self.version == 2 else 'memory.oom_control'
        result = {k: int(v) for k, v in
                  (line.split() for line in (self.path/filename).read_text().splitlines())}
        if 'oom_kill' not in result or any(v < 0 for v in result.values()):
            raise RuntimeError('Actual OOM-kill counter is unavailable or invalid')
        if self.version == 1 and result.get('oom_kill_disable') != 0:
            raise RuntimeError('Kernel OOM killing must remain enabled')
        return result

    def check(self):
        self.latest = self.read_events()
        if self.latest['oom_kill'] < self.initial['oom_kill']:
            raise RuntimeError('OOM-kill counter decreased')
        hit = self.latest['oom_kill'] > self.initial['oom_kill']
        if hit and self.first_detection_ns is None:
            self.first_detection_ns = time.monotonic_ns()
            self.persist()
        return hit

    def evidence(self):
        name = 'memory.peak' if self.version == 2 else 'memory.max_usage_in_bytes'
        try:
            peak = int((self.path/name).read_text().strip())
        except (OSError, ValueError):
            peak = None
        return {'path': str(self.path), 'cgroup_version': self.version,
                'memory_max_bytes': self.limit, 'memory_swap_max_bytes': 0,
                'memory_peak_bytes': peak, 'events_initial': self.initial,
                'events_final': self.latest,
                'oom_kill_observed': self.latest['oom_kill'] > self.initial['oom_kill'],
                'first_oom_observed_monotonic_ns': self.first_detection_ns,
                'resources': self.resources}

    def persist(self):
        tmp = self.output.with_suffix('.tmp')
        tmp.write_text(json.dumps(self.evidence(), indent=2, sort_keys=True)+'\n')
        tmp.replace(self.output)
