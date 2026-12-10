"""Read actual Linux limits; systemd accepting a property is not evidence."""
import os
from pathlib import Path


def memberships(path=Path('/proc/self/cgroup')):
    out = {}
    for line in Path(path).read_text().splitlines():
        _hierarchy, controllers, group = line.split(':', 2)
        if not group.startswith('/') or '..' in Path(group).parts:
            raise RuntimeError('Invalid cgroup membership')
        for name in controllers.split(','):
            out[name] = group
    return out


def actual_limits(unit, cpus, memory_bytes, membership=Path('/proc/self/cgroup'),
                  root=Path('/sys/fs/cgroup'), affinity=None):
    """Require one dedicated worker subtree and exactly sixteen CPU bandwidth."""
    root = Path(root)
    groups = memberships(membership)
    unit = unit if unit.endswith('.service') else unit+'.service'
    affinity = set(os.sched_getaffinity(0) if affinity is None else affinity)
    if affinity != set(cpus) or len(affinity) != 16:
        raise RuntimeError('Worker affinity must equal the sixteen assigned CPUs')
    unified = groups.get('')
    for mount in (root, root/'unified'):
        if unified and (mount/unified.lstrip('/')/'cpu.max').exists():
            cpu = memory = mount/unified.lstrip('/')
            version = 2
            break
    else:
        if not {'cpu', 'memory'} <= set(groups):
            raise RuntimeError('CPU and memory controllers are not available')
        cpu, memory = (root/'cpu'/groups['cpu'].lstrip('/'),
                       root/'memory'/groups['memory'].lstrip('/'))
        version = 1
    if cpu.name != unit or memory.name != unit:
        raise RuntimeError('CPU and memory limits are not dedicated to this worker')
    if version == 2:
        quota_s, period_s = (cpu/'cpu.max').read_text().split()
        quota = -1 if quota_s == 'max' else int(quota_s)
        period = int(period_s)
        limit = int((memory/'memory.max').read_text().strip())
        swap = (memory/'memory.swap.max').read_text().strip()
        if swap != '0' or (memory/'memory.oom.group').read_text().strip() != '0':
            raise RuntimeError('No-swap and non-group OOM policy are required')
    else:
        quota = int((cpu/'cpu.cfs_quota_us').read_text().strip())
        period = int((cpu/'cpu.cfs_period_us').read_text().strip())
        limit = int((memory/'memory.limit_in_bytes').read_text().strip())
        total = int((memory/'memory.memsw.limit_in_bytes').read_text().strip())
        if total != limit or (memory/'memory.use_hierarchy').read_text().strip() != '1':
            raise RuntimeError('Hierarchical memory cap without swap is required')
    if period <= 0 or quota != 16*period:
        raise RuntimeError('Actual whole-tree CPU quota is not sixteen CPUs')
    if limit != memory_bytes:
        raise RuntimeError('Actual whole-tree memory cap differs from the job')
    return {'cgroup_version': version, 'cpu_cgroup_path': str(cpu),
            'memory_cgroup_path': str(memory), 'cpu_quota_us': quota,
            'cpu_period_us': period, 'memory_max_bytes': limit,
            'memory_swap_max_bytes': 0, 'effective_cpu_ids': sorted(affinity),
            'cpu_quota_is_cgroup_hard_limit': True,
            'memory_is_cgroup_hard_limit': True,
            'cpu_quota_scope': 'worker, main solver and every fork descendant together',
            'cpu_affinity_source': 'sched_getaffinity; all descendant threads checked',
            'cpuset_cgroup_hard_limit': False}
