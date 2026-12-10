"""Check sparse-window admission and live timing without starting a solver."""

import json
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from arithmetic import gate, native_observer, owner
from arithmetic.donor_witness import Grace, established_open
from arithmetic.policy import FAMILIES, NS, SLOTS, final_mark, forecast_for, pick_alert


class SparseWindowTests(unittest.TestCase):
    def test_lia_early_native_solve_excludes_nomination_even_with_missing_telemetry(self):
        for family in FAMILIES['QF_LIA']:
            for state, solve, expected in (
                ('SOLVED', 200 * NS - 1, 'NOT_SELECTED'),
                ('SOLVED', 200 * NS, 'UNKNOWN'),
                ('INDETERMINATE', None, 'UNKNOWN'),
            ):
                with self.subTest(family=family, terminal_state=state, solve=solve):
                    report = {'nomination': None, 'v6': None, 'case': {'logic': 'QF_LIA', 'family': family},
                              'terminal': {'state': state, 'solve_upper_elapsed_ns': solve}}
                    self.assertEqual(final_mark(report), {'state': expected, 'at_ns': None})

    def test_marker_guard_runs_after_staging_and_rejects_expired_publication(self):
        with TemporaryDirectory() as work:
            path = Path(work) / 'nomination.json'
            staged = path.with_name('.nomination.json.pending')

            def admission():
                self.assertFalse(path.exists())
                self.assertEqual(json.loads(staged.read_bytes()), {'at_ns': 1})
                return False

            owner.save(path, {'at_ns': 1}, before_link=admission)
            self.assertFalse(path.exists())
            self.assertFalse(staged.exists())

        capture = SimpleNamespace(scan=Mock(), last_negative=object())
        with patch.object(owner, 'established_open', return_value={'verified_open_ns': 21}):
            with patch.object(owner.time, 'monotonic_ns', side_effect=[20, 22]):
                self.assertFalse(owner.may_publish(capture, cutoff=21))
        capture.scan.assert_called_once_with(force=True)

    def test_nia_confirmation_requires_two_valid_slots_and_a_fresh_recheck(self):
        start = NS
        root = {'pid': 1024, 'start_ticks': '512'}
        clock = {'query_start_ns': start, 'query_deadline_ns': start + 600 * NS}
        capture = SimpleNamespace(root=root, pid=root['pid'], time=clock, job={'job_id': 'x'},
                                  profile='p', disabled=False)

        def frame(slot):
            return native_observer.PREFIX + json.dumps({
                'schema': 'cvc5_native_timeout_forecast_vector_v6', 'mode': 'observe',
                'provider_calls': 0, 'publisher_pid': root['pid'],
                'query_start_ns': start, 'capture_ns': start + slot * NS,
                'ready_ns': start + slot * NS + 1, 'nominal_s': slot,
                'input_logic_id': native_observer.INPUT_LOGICS['QF_NIA'], 'host_profile_sha256': 'p',
                'capacity_or_identity_fault': False, 'features': [1] * len(native_observer.FEATURES),
            }).encode() + b'\n'

        def witness(slot):
            return {**clock, 'job_id': 'x', 'host_profile_sha256': 'p', 'root_handle': root,
                    'event': 'negative_complete_stdout_snapshot', 'scan_before_ns': start + slot * NS + 2,
                    'root_observation_after_ns': start + slot * NS + 3, 'complete_prefix_scan': True,
                    'append_only_verified': True, 'root_PID_start_UID_match': True,
                    'owned_root_live_after_scan': True, 'partial_terminal_candidate': False}

        with TemporaryDirectory() as work:
            folder = Path(work)
            (folder / 'stderr.txt').touch()
            tail = forecast_for('QF_NIA', 'AProVE')(folder, capture)
            try:
                tail.predict = lambda _progress, _age: .9
                tail.owned = lambda _pid, _root: True
                recheck = Grace(capture, established_open)
                for slot in (30, 45, 60):
                    self.assertTrue(tail._dispatch(frame(slot), witness(slot)))
                self.assertEqual(tail.report()['eligible_nominal_slots_s'], list(SLOTS['QF_NIA']))
                self.assertEqual(tail.report()['scored_nominal_slots_s'], [30, 60])
                self.assertEqual(tail.report()['confirmed_nominal_slots_s'], [30, 60])
                self.assertIsNone(pick_alert('QF_NIA', 'AProVE', tail, recheck, None))
                recheck.schedule(tail.nomination)
                recheck.accept(witness(89))
                self.assertIsNone(recheck.result)
                recheck.accept({**witness(90), 'partial_terminal_candidate': True})
                self.assertIsNone(recheck.result)
                recheck.accept(witness(91))
                self.assertEqual(pick_alert('QF_NIA', 'AProVE', tail, recheck, None),
                                 {'at_ns': 91 * NS + 3, 'basis': 'score_then_open'})
            finally:
                tail.finish()

    def test_lia_fallback_is_family_specific_and_has_an_actual_cutoff(self):
        origin = gate.SECOND
        forecast = SimpleNamespace(origin=origin, warnings={})
        timer = {'verified_open_ns': origin + 239 * NS}
        self.assertIsNone(pick_alert('QF_LIA', 'nec-smt', forecast, None, timer))
        self.assertEqual(pick_alert('QF_LIA', '20180326-Bromberger', forecast, None, timer),
                         {'at_ns': 239 * NS, 'basis': 'clock239'})
        timer['verified_open_ns'] = origin + 240 * NS + 1
        self.assertIsNone(pick_alert('QF_LIA', '20180326-Bromberger', forecast, None, timer))
