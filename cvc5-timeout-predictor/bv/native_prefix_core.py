"""Pure prefix checks extracted by import_validated_prefix.py."""
from hashlib import sha256
import json

SECOND = NS = 10**9


def key(row):
    return row['pid'],row['context'],row.get('coverage_stream',row.get('stream'))


def at_cutoff(data, control, *, cutoff_s, t0, inventory, inventory_verified, evaluated=None):
    """Model the receiver's in-custody prefix check after existing frame evaluation.

    `inventory` is external verified owned worker births and registered lifetimes,
    not the set inferred from whichever registration packets arrived. In the
    fixture only, the fixture parent owns the spawned exact process and serial.
    """
    if not inventory_verified or not inventory:
        return 'UNKNOWN_UNPROVED_WORKER_INVENTORY'
    if evaluated is None:
        return 'UNKNOWN_UNPROVED_RECEIVER_EVALUATION'
    due=t0+cutoff_s*SECOND
    if any(row['query_start_ns']!=t0 for row in control):
        return 'UNKNOWN_CLOCK'
    before=[p for p in data if p['observed_ns']<=due]
    if any(key(p) not in inventory for p in before):
        return 'UNKNOWN_UNREGISTERED_WORKER'
    control_types={'register','generation','watermark','closed'}
    if any((p['birth_ns']<=due and key(p) not in inventory) or p['event'] not in control_types for p in control):
        return 'UNKNOWN_UNREGISTERED_WORKER'
    for stream in inventory:
        records=[r for r in control if key(r)==stream]
        starts=[r for r in records if r['event']=='register']
        if len(starts)!=1 or starts[0]['birth_ns']>due or starts[0]['watermark_ns']!=starts[0]['birth_ns']:
            return 'UNKNOWN_MISSING_REGISTRATION'
        seals=[r for r in records if (r['event']=='watermark' and r['cutoff_s']==cutoff_s
                                     and due<r['watermark_ns']<=t0+600*SECOND)
                                   or (r['event']=='closed' and r['watermark_ns']<=due)]
        if len(seals)!=1:
            return 'UNKNOWN_MISSING_OR_AMBIGUOUS_CUTOFF_WATERMARK'
        checkpoint=seals[0]
        if (checkpoint['registration_lost'] or any(checkpoint[k] for k in ('control_failures','data_drops','format_failures',
              'unknown_skips','clock_failures','epoch_failures'))
            or checkpoint['safe_points']!=checkpoint['attempt_high']+checkpoint['verified_skips']
            or checkpoint['sent']!=checkpoint['attempt_high']):
            return 'UNKNOWN_PRODUCER_LOSS_OR_UNPROVED_OPPORTUNITY'
        recent=[r for r in records if r['event']=='generation' and r['watermark_ns']<=due]
        if checkpoint['generation']!=checkpoint['boundaries'] or len(recent)!=checkpoint['boundaries'] or [r['generation'] for r in recent]!=list(range(1,checkpoint['generation']+1)):
            return 'UNKNOWN_GENERATION_BOUNDARY'
        read=[p for p in before if key(p)==stream]
        hi=checkpoint['attempt_high']
        if len(read)!=hi or [r['coverage_seq'] for r in read]!=list(range(1,hi+1)):
            return 'UNKNOWN_RECEIVER_PREFIX_GAP'
        if any(evaluated.get((stream,p['coverage_seq'])) != packet_identity(p) for p in read):
            return 'UNKNOWN_RECEIVER_EVALUATION_GAP'
        if any(not t0<=p['origin_ns']<=p['end_ns']<=p['observed_ns']
               or p['structure_generation']!=max((r['generation'] for r in recent if r['watermark_ns']<=p['observed_ns']),default=0)
               for p in read):
            return 'UNKNOWN_CLOCK_OR_EPOCH'
    return 'COMPLETE_PREFIX'


def packet_identity(packet):
    body=json.dumps(packet,sort_keys=True,separators=(',',':')).encode('ascii')
    return sha256(body).hexdigest()


def reconcile(t0,pid,data,ctrl,*,cutoff,source_root_authenticated,evaluated):
    """Proof shape behind future signed custody, with no raw exports or solver role."""
    if not source_root_authenticated:
        return 'UNKNOWN_OWNER_UNPROVED'
    bound=t0+cutoff*NS
    if any(row['pid']!=pid for row in data+ctrl):
        return 'UNKNOWN_NON_DIRECT_CHILD_OR_WRONG_ROOT'
    coverage=[r for r in ctrl if r['control']=='bv_phase_coverage']
    reg=[r for r in ctrl if r['control']=='bv_direct_registry']
    if any(r['query_start_ns']!=t0 for r in reg+coverage):
        return 'UNKNOWN_ROOT_CLOCK'
    route=[r for r in reg if r['event']=='driver_direct_qfbv']
    if (len(route)!=1 or not (route[0]['eager'] and route[0]['cadical'] and route[0]['api0'])
        or route[0]['native_portfolio_worker_N']!=0 or not t0<=route[0]['observed_ns']<=bound):
        return 'UNKNOWN_UNVERIFIED_DIRECT_EAGER_CADICAL_API0'
    seal=[r for r in reg if r['event']=='registry_cutoff' and r['cutoff_s']==cutoff
          and bound<r['observed_ns']<=t0+600*NS]
    if len(seal)!=1:
        return 'UNKNOWN_NO_AUTHENTICATED_REGISTRY_HEARTBEAT'
    checkpoint=seal[0]
    marks=[r for r in coverage if r['event']=='watermark' and r['cutoff_s']==cutoff
           and r['stream']==checkpoint['stream'] and r['context']==checkpoint['context']
           and r['watermark_ns']==checkpoint['observed_ns']]
    if len(marks)!=1:
        return 'UNKNOWN_UNMATCHED_REGISTRY_AND_PRODUCER_WATERMARKS'
    high=checkpoint['lifetime_high']
    all_born=[r for r in reg if r['event'] in ('observer_attached','observer_attach_failed') and r['stream']<=high]
    if sorted(r['stream'] for r in all_born)!=list(range(1,high+1)):
        return 'UNKNOWN_MISSING_LIFETIME_ORDINAL'
    if any(r['observed_ns']!=r['birth_ns'] or r['birth_ns']<route[0]['observed_ns'] for r in all_born):
        return 'UNKNOWN_LIFETIME_CLOCK_MISMATCH'
    if any(r['event']=='observer_attach_failed' for r in all_born if r['observed_ns']<=bound):
        return 'UNKNOWN_EXPLICIT_ATTACH_FAILURE'
    relevant={key(r) for r in all_born if r['observed_ns']<=bound}
    if not relevant:
        return 'UNKNOWN_NO_PROVEN_ELIGIBLE_LIFETIME'
    return at_cutoff(data,coverage,cutoff_s=cutoff,t0=t0,inventory=relevant,inventory_verified=True,
                              evaluated=evaluated)


def event(rows,kind):
    return [x for x in rows if x['event']==kind]


def boundary_reconcile(t0, pid, data, records, *, h, evaluated):
    """Strict typed lifecycle envelope after owned root and evaluation checks."""
    due=t0+h*SECOND
    coverage=[r for r in records if r['control']=='bv_phase_coverage']
    witness=[r for r in records if r['control']=='bv_direct_registry']
    if any(r['tid']!=pid for r in witness):
        return 'UNKNOWN_WRONG_SAME_PROCESS_THREAD'
    seal=[r for r in event(witness,'registry_cutoff') if r['cutoff_s']==h]
    if len(seal)!=1:
        return 'UNKNOWN_NO_AUTHENTICATED_LIFETIME_CUTOFF'
    top=seal[0]['lifetime_high']
    attachment=[r for r in event(witness,'observer_pre_attach') if r['stream']<=top]
    if sorted(r['stream'] for r in attachment)!=list(range(1,top+1)):
        return 'UNKNOWN_PRE_ATTACH_ORDINAL'
    normalized=[]
    for new in attachment:
        stamp=new['observed_ns']
        if new['birth_ns']!=stamp:
            return 'UNKNOWN_PRE_ATTACH_CLOCK'
        related=[r for r in witness if r.get('stream')==new['stream']]
        if any(r['context']!=new['context'] or r['tid']!=new['tid'] or r['birth_ns']!=stamp for r in related):
            return 'UNKNOWN_CROSS_LIFETIME_RECEIPT'
        if stamp>due:
            continue
        attach=event(related,'observer_attached')
        if len(attach)!=1 or not stamp<=attach[0]['observed_ns']<=due:
            return 'UNKNOWN_PENDING_OR_FAILED_ATTACH'
        a=attach[0]['observed_ns']
        same=[r for r in coverage if r['stream']==new['stream']]
        registers=event(same,'register')
        if len(registers)!=1 or registers[0]['birth_ns']!=a or registers[0]['context']!=new['context']:
            return 'UNKNOWN_ATTACH_AND_DATA_REGISTRATION_MISMATCH'
        before_detach=[r for r in event(related,'observer_pre_detach') if r['observed_ns']<=due]
        successes=[r for r in event(related,'observer_detached') if r['observed_ns']<=due]
        failures=[r for r in event(related,'observer_detach_failed') if r['observed_ns']<=due]
        closed=[r for r in event(same,'closed') if r['watermark_ns']<=due]
        if before_detach or successes or failures or closed:
            if (len(before_detach)!=1 or len(successes)!=1 or len(closed)!=1 or failures
                or not a<=before_detach[0]['observed_ns']<=successes[0]['observed_ns']==closed[0]['watermark_ns']):
                return 'UNKNOWN_PENDING_OR_UNVERIFIED_DETACH'
        normalized.append({**attach[0],'birth_ns':a})
    # Apply the original evaluator only after proving the augmented boundary
    # and translating the old field's register-time convention in custody.
    old_scope=[r for r in witness if r['event'] in ('driver_direct_qfbv','registry_cutoff')]
    return reconcile(t0,pid,data,[*coverage,*old_scope,*normalized],cutoff=h,
                              source_root_authenticated=True,evaluated=evaluated)
