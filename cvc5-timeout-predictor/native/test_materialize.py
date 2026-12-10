"""Small local source/lock tests. No compiler, solver, network or account."""
from copy import deepcopy
from hashlib import sha256
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import materialize as m


class Checks(unittest.TestCase):
    def fixture(self,root):
        store=root/'workspace';store.mkdir();source=store/'tiny.h';raw=b'#pragma once\nconstexpr int answer = 42;\n'
        source.write_bytes(raw);source.chmod(0o444)
        lock={'schema':m.SCHEMA,'binary_reproducibility_tested':False,
              'stacks':{'arithmetic':{},'bv':{}},'translation_units':{},
              'files':[{'target':'base/tiny.h','source':{'store':'workspace','path':'tiny.h'},
                        'sha256':sha256(raw).hexdigest(),'size_bytes':len(raw)}]}
        data=m.encode(lock);path=root/'source_lock.json';path.write_bytes(data)
        return store,source,lock,data,path

    def test_01_materialize_verify_and_source_mutation_rejection(self):
        with tempfile.TemporaryDirectory()as name:
            root=Path(name);store,source,lock,raw,path=self.fixture(root)
            loaded,data=m.load_lock(path,sha256(raw).hexdigest());stores={'workspace':store,'data':store}
            with patch.object(m,'HERE',root):r=m.materialize(loaded,data,stores,root/'snapshot')
            self.assertEqual(r['state'],'SNAPSHOT_VERIFIED')
            self.assertEqual(m.verify(lock,raw,root/'snapshot')['file_N'],1)
            copied=root/'snapshot/base/tiny.h';copied.chmod(0o644)
            self.assertEqual(m.verify(lock,raw,root/'snapshot')['state'],'SNAPSHOT_VERIFIED')
            with self.assertRaises(ValueError):m.verify(lock,raw,root/'snapshot',require_readonly=True)
            copied.chmod(0o444)
            with patch.object(m,'HERE',root):
                with self.assertRaises(ValueError):m.materialize(lock,raw,stores,root/'snapshot')
            source.chmod(0o644);source.write_bytes(b'changed')
            with self.assertRaises(ValueError):m.check(lock,stores)

    def test_02_forbidden_members_credentials_traversal_and_operational_scripts(self):
        with tempfile.TemporaryDirectory()as name:
            root=Path(name);store,source,lock,raw,path=self.fixture(root)
            for target in ('../escape.h','base/input.smt2','base/lib.a','base/api_key.txt',
                           'base/.ssh/config','base/.env','views/arithmetic/dispatch.py'):
                bad=deepcopy(lock);bad['files'][0]['target']=target;data=m.encode(bad);path.write_bytes(data)
                with self.assertRaises(ValueError):m.load_lock(path,sha256(data).hexdigest())
            for raw in (b'\x7fELFxxxxxxxx',b'int a;\0'):
                with self.assertRaises(ValueError):m.text_only(raw,'header.h')

    def test_03_source_symlink_and_snapshot_extra_file_fail_closed(self):
        with tempfile.TemporaryDirectory()as name:
            root=Path(name);store,source,lock,raw,path=self.fixture(root);stores={'workspace':store,'data':store}
            (store/'link.h').symlink_to(source)
            bad=deepcopy(lock);bad['files'][0]['source']['path']='link.h'
            with self.assertRaises(ValueError):m.check(bad,stores)
            with patch.object(m,'HERE',root):m.materialize(lock,raw,stores,root/'snapshot')
            (root/'snapshot'/'extra.txt').write_text('not listed')
            with self.assertRaises(ValueError):m.verify(lock,raw,root/'snapshot')

    def test_04_real_lock_per_TU_views_and_notice_inventory(self):
        path=Path(__file__).resolve().parent/'source_lock.json'
        if not path.exists():self.skipTest('Real source lock not created yet')
        raw=path.read_bytes();lock,_=m.load_lock(path,sha256(raw).hexdigest());files={r['target']:r for r in lock['files']}
        self.assertEqual(lock['stacks']['arithmetic']['core_sha256'],'d83e88fcf8cc91f770b639f3d56c6febc1de4bebc6a489573b4204cd278f1a05')
        self.assertEqual(lock['stacks']['bv']['core_sha256'],'f389376c9b819bed3ee3749ea07604c72831d9f2cb161dc1d8e4d5d41ae7a20a')
        for stack,units in lock['translation_units'].items():
            self.assertEqual(len(units),9)
            for unit in units:
                self.assertIn(unit['source'],files)
                for rank,entry in enumerate(unit['include_search_order']):
                    self.assertTrue(entry['directory'].endswith(f'/include_{rank:02d}'))
                for dep in unit['dependencies']:
                    self.assertTrue(dep['snapshot_paths'])
                    self.assertTrue(all(files[p]['sha256']==dep['sha256']for p in dep['snapshot_paths']))
        self.assertIn('base/hook_overlay/cvc5/upstream/COPYING',files)
        self.assertIn('base/hook_overlay/cvc5/upstream/AUTHORS',files)
        self.assertIn('cadical/arithmetic/LICENSE',files);self.assertIn('cadical/bv/LICENSE',files)
        self.assertFalse(any(Path(p).suffix.lower()in m.FORBIDDEN for p in files))


if __name__=='__main__':unittest.main(verbosity=2)
