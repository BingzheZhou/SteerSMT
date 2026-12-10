"""Offline, source-only materialization of the two tested observer stacks.

This copies only the finite SHA-locked text inventory. It never compiles,
executes a solver, accesses a network, or copies a binary/archive/benchmark.
"""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import stat
import tempfile

HERE=Path(__file__).resolve().parent
SCHEMA='steersmt_tested_cvc5_native_source_lock_v1'
LIMIT=32*1024**2
FORBIDDEN={'.smt','.smt2','.cnf','.a','.o','.so','.dll','.exe','.zip','.gz','.xz','.tar','.key','.pem','.csv'}
DENIED=re.compile(r'(^|[._-])(credentials?|api[-_]?keys?|private[-_]?keys?|id_rsa|id_ed25519)([._-]|$)',re.I)


def need(ok,message):
    if not ok:raise ValueError(message)


def encode(value):return (json.dumps(value,sort_keys=True,indent=2,allow_nan=False)+'\n').encode()


def beneath(path,root):
    try:path.relative_to(root);return True
    except ValueError:return False


def relative(name):
    need(type(name)is str and name and '\\'not in name,'One relative POSIX source path')
    p=PurePosixPath(name)
    need(not p.is_absolute() and all(s not in ('','..','.')for s in p.parts)
         and str(p)==name and not any(DENIED.search(s)or s=='.ssh'or s.startswith('.env')for s in p.parts),
         'No traversal, credentials or ambiguous paths')
    return p


def text_only(raw,name):
    need(0<len(raw)<=LIMIT and b'\0'not in raw and not raw.startswith(b'\x7fELF')
         and Path(name).suffix.lower()not in FORBIDDEN,'Source/notices only, no binary or benchmark')
    raw.decode('utf-8')


def load_lock(path,digest):
    raw=Path(path).read_bytes()
    need(sha256(raw).hexdigest()==digest,'Explicit source-lock SHA differs')
    lock=json.loads(raw)
    need(lock['schema']==SCHEMA and lock['binary_reproducibility_tested']is False
         and set(lock['stacks'])=={'arithmetic','bv'} and type(lock['files'])is list
         and 0<len(lock['files'])<20000,'Exact source snapshot contract')
    found=set()
    for row in lock['files']:
        target=relative(row['target']);source=row['source']
        need(target.parts[0]in('base','views','cadical','notices') and str(target)not in found
             and set(source)=={'store','path'} and source['store']in('workspace','data')
             and re.fullmatch('[0-9a-f]{64}',row['sha256'])is not None
             and type(row['size_bytes'])is int and 0<row['size_bytes']<=LIMIT,'Finite source-only row')
        relative(source['path']);found.add(str(target))
        need(Path(str(target)).suffix.lower()not in FORBIDDEN,'Forbidden output member')
        if Path(str(target)).suffix=='.py':
            need(str(target).startswith('base/hook_overlay/cvc5/upstream/src/'),
                 'Only pinned upstream source-generation Python, no operational scripts')
    return lock,raw


def source_bytes(row,stores):
    source=row['source'];root=stores[source['store']]
    path=root/str(relative(source['path']))
    need(path.resolve(strict=True)==path and beneath(path,root),'Canonical source inside supplied store')
    fd=os.open(path,os.O_RDONLY|os.O_CLOEXEC|os.O_NOFOLLOW|os.O_NONBLOCK)
    try:
        before=os.fstat(fd)
        need(stat.S_ISREG(before.st_mode) and before.st_uid==os.getuid()
             and before.st_size==row['size_bytes'],'Exact retained source file')
        raw=os.read(fd,LIMIT+1)
        after=os.fstat(fd)
        identity=lambda s:(s.st_dev,s.st_ino,s.st_size,s.st_mtime_ns,s.st_ctime_ns)
        need(identity(before)==identity(after)==identity(path.lstat())
             and len(raw)==before.st_size and sha256(raw).hexdigest()==row['sha256'],
             'Stable exact source bytes')
        text_only(raw,row['target']);return raw
    finally:os.close(fd)


def check(lock,stores):
    total=0
    for row in lock['files']:total+=len(source_bytes(row,stores))
    return {'state':'ALL_LOCKED_SOURCE_BYTES_MATCH','file_N':len(lock['files']),
            'source_bytes':total,'compiler_invocations':0,'solver_queries':0,
            'provider_calls':0,'network_calls':0,'binary_reproducibility_tested':False}


def verify(lock,lock_raw,output,*,require_readonly=False):
    output=Path(output).resolve(strict=True)
    expected={r['target']for r in lock['files']}|{'source_lock.json','snapshot_manifest.json'}
    actual=set()
    for p in output.rglob('*'):
        need(not p.is_symlink(),'No snapshot symlink')
        if p.is_file():actual.add(p.relative_to(output).as_posix())
    need(actual==expected,'Snapshot has missing or unlisted members')
    need((output/'source_lock.json').read_bytes()==lock_raw,'Original portable source lock preserved')
    for row in lock['files']:
        path=output/row['target'];raw=path.read_bytes();text_only(raw,row['target'])
        need(len(raw)==row['size_bytes'] and sha256(raw).hexdigest()==row['sha256'],
             'Snapshot source content changed')
        need(not require_readonly or not path.stat().st_mode&0o222,'Fresh materialized source is writable')
    manifest=json.loads((output/'snapshot_manifest.json').read_bytes())
    need(manifest['source_lock_sha256']==sha256(lock_raw).hexdigest()
         and manifest['file_N']==len(lock['files']) and manifest['binary_reproducibility_tested']is False,
         'Exact snapshot manifest')
    return {'state':'SNAPSHOT_VERIFIED','source_lock_sha256':sha256(lock_raw).hexdigest(),
            'file_N':len(lock['files']),'source_bytes':sum(r['size_bytes']for r in lock['files']),
            'compiler_invocations':0,'solver_queries':0,'provider_calls':0,'network_calls':0,
            'binary_reproducibility_tested':False}


def materialize(lock,lock_raw,stores,output):
    output=Path(output).absolute()
    need(output.parent.resolve(strict=True)==output.parent and beneath(output.parent,HERE)
         and not os.path.lexists(output),'Fresh output confined to this native release directory')
    # Validate all inputs before creating the new snapshot namespace.
    result=check(lock,stores)
    need(shutil.disk_usage(output.parent).free>2*result['source_bytes']+64*1024**2,'Bounded source disk admission')
    temporary=Path(tempfile.mkdtemp(prefix='.source_snapshot_',dir=output.parent))
    try:
        for row in lock['files']:
            path=temporary/row['target'];path.parent.mkdir(parents=True,exist_ok=True)
            raw=source_bytes(row,stores)
            with path.open('xb')as stream:stream.write(raw)
            path.chmod(0o444)
        (temporary/'source_lock.json').write_bytes(lock_raw);(temporary/'source_lock.json').chmod(0o444)
        manifest={'schema':'steersmt_tested_cvc5_native_source_snapshot_v1',
                  'source_lock_sha256':sha256(lock_raw).hexdigest(),'file_N':len(lock['files']),
                  'stacks':lock['stacks'],'binary_reproducibility_tested':False,
                  'per_TU_precedence_preserved_in':'source_lock.json:translation_units',
                  'compiler_invocations':0,'solver_queries':0,'provider_calls':0,'network_calls':0}
        (temporary/'snapshot_manifest.json').write_bytes(encode(manifest));(temporary/'snapshot_manifest.json').chmod(0o444)
        verify(lock,lock_raw,temporary,require_readonly=True)
        need(not os.path.lexists(output),'Fresh snapshot destination changed')
        temporary.rename(output)
    except BaseException:
        shutil.rmtree(temporary);raise
    return verify(lock,lock_raw,output,require_readonly=True)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--lock',type=Path,default=HERE/'source_lock.json')
    parser.add_argument('--lock-sha256',required=True)
    action=parser.add_mutually_exclusive_group(required=True)
    action.add_argument('--check',action='store_true')
    action.add_argument('--materialize',action='store_true')
    action.add_argument('--verify',type=Path)
    parser.add_argument('--workspace-root',type=Path)
    parser.add_argument('--data-root',type=Path)
    parser.add_argument('--output',type=Path)
    args=parser.parse_args();lock,raw=load_lock(args.lock,args.lock_sha256)
    if args.verify:result=verify(lock,raw,args.verify)
    else:
        need(args.workspace_root is not None and args.data_root is not None,'Explicit existing source stores')
        stores={k:p.resolve(strict=True)for k,p in [('workspace',args.workspace_root),('data',args.data_root)]}
        need(all(p.is_dir()for p in stores.values()),'Existing local source stores')
        if args.check:result=check(lock,stores)
        else:
            need(args.output is not None,'Explicit fresh native snapshot destination')
            result=materialize(lock,raw,stores,args.output)
    print(json.dumps(result,sort_keys=True))


if __name__=='__main__':main()
