"""Predict a 600 s cvc5 timeout on one LIA, LRA or NIA formula."""

import argparse
from functools import partial
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess

from bv.runner import physical_cpus, runtime_command

from .owner import run_one, save
from .policy import FAMILIES, final_mark, forecast_for, pick_alert


ARCHIVE_MANIFEST_SHA = 'aaff90b4fdb6d939d18e52036ba4c7814845916b82a4db88fe05c8f0b306323e'
SIMPLE_ENV = {'PATH': '/usr/bin:/bin', 'LANG': 'C'}


def file_sha(path):
    with path.open('rb') as stream:
        return sha256_iter(stream)


def sha256_iter(stream):
    digest = sha256()
    for chunk in iter(lambda: stream.read(1024 * 1024), b''):
        digest.update(chunk)
    return digest.hexdigest()


def archive_runtime(bundle):
    manifest_path = bundle / 'manifest.json'
    if file_sha(manifest_path) != ARCHIVE_MANIFEST_SHA:
        raise ValueError('Expected the archived arithmetic runtime manifest')
    manifest = json.loads(manifest_path.read_bytes())
    for record in manifest['archive_members']:
        path = bundle / record['path']
        if path.resolve(strict=True) != path or path.stat().st_size != record['size_bytes']:
            raise ValueError('Unexpected runtime member location or size: ' + record['path'])
        if file_sha(path) != record['sha256']:
            raise ValueError('Runtime member changed: ' + record['path'])
    libs = sorted((bundle / 'lib').iterdir())
    if len(libs) != 51 or not all(path.is_file() and path.resolve() == path for path in libs):
        raise ValueError('Expected the 51 pinned runtime library files')
    binary = bundle / 'bin/cvc5'
    inhibit = ':'.join(['', str(binary), *(p.name for p in libs), *map(str, libs)])
    prefix = [str(bundle / 'loader/ld-linux-x86-64.so.2'), '--inhibit-cache', '--inhibit-rpath',
              inhibit, '--library-path', str(bundle / 'lib')]
    output = subprocess.check_output(prefix + ['--list', str(binary)], env=SIMPLE_ENV, timeout=15, text=True)
    mapped = {line.split(' => ', 1)[1].split()[0] for line in output.splitlines() if ' => ' in line}
    if mapped != {prefix[0], *map(str, libs)}:
        raise ValueError('Loader mapped libraries outside the pinned runtime')
    return prefix + [str(binary)], {str(binary), str(bundle / 'lib/libcvc5.so.1'),
                                    str(bundle / 'lib/libcvc5parser.so.1')}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    runtime = parser.add_mutually_exclusive_group(required=True)
    runtime.add_argument('--runtime-bundle', type=Path, help='extracted original arithmetic bundle')
    runtime.add_argument('--runtime-manifest', type=Path, help='path-and-hash manifest for a local build')
    parser.add_argument('--logic', choices=FAMILIES, required=True)
    parser.add_argument('--family', required=True)
    parser.add_argument('--input', type=Path, required=True, help='one single-query SMT-LIB file')
    parser.add_argument('--output', type=Path, required=True, help='new run directory')
    parser.add_argument('--cpus', help='16 comma-separated CPU IDs, one per physical core on the same NUMA node')
    parser.add_argument('--host-load-max', type=float, default=60.0)
    args = parser.parse_args()
    if args.family not in FAMILIES[args.logic]:
        parser.error(f'--family for {args.logic} must be one of {", ".join(FAMILIES[args.logic])}')
    if not 0 < args.host_load_max <= 100:
        parser.error('--host-load-max must be between 0 and 100')
    os.umask(0o077)
    try:
        cpus = sorted(physical_cpus(args.cpus))
        if args.runtime_bundle is None:
            prefix, mappings = runtime_command(args.runtime_manifest)
        else:
            prefix, mappings = archive_runtime(args.runtime_bundle.resolve(strict=True))
        source = args.input.resolve(strict=True)
        if not source.is_file():
            raise ValueError('Expected a regular SMT-LIB file')
        folder = args.output.resolve()
        folder.mkdir(mode=0o700)
        input_copy = folder / 'input.smt2'
        shutil.copyfile(source, input_copy)
        input_copy.chmod(0o400)
        digest = file_sha(input_copy)
        row = {'id': digest, 'logic': args.logic, 'family': args.family}
        settings = json.loads(Path(__file__).with_name('environment.json').read_bytes())
        profile = sha256(json.dumps({'runtime': prefix, 'cpus': cpus, 'host_load_max': args.host_load_max},
                                    sort_keys=True).encode()).hexdigest()
        result = run_one(folder, row, input_copy, settings, list(prefix), set(map(str, mappings)), profile, cpus,
                         forecast_for(args.logic, args.family), partial(pick_alert, args.logic, args.family),
                         args.host_load_max)
        summary = {'input_sha256': digest, 'logic': args.logic, 'family': args.family,
                   'latest_alert_s': 240, 'query_budget_s': 600, 'prediction': final_mark(result),
                   'native_state': result['terminal']['state'], 'provider_calls': 0}
        save(folder / 'prediction.json', summary)
        print(json.dumps(summary, sort_keys=True))
    except (OSError, subprocess.SubprocessError, ValueError) as error:
        parser.exit(1, str(error) + '\n')


if __name__ == '__main__':
    main()
