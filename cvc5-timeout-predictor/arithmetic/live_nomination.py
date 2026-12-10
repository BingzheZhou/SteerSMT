"""Collect native safe-point datagrams within one original solver invocation."""
import json
import os
import socket
import struct

NS = 10**9
FRONTENDS = {'minisat_cdclt', 'cadical_cdclt', 'eager_bv'}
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
