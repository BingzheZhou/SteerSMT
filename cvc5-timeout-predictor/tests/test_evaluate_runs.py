import json
from pathlib import Path
import tempfile
import unittest

from evaluate_runs import BV_ANALYSIS_SCHEMA, REPEAT, SECOND, evaluate


class EvaluateRunsTests(unittest.TestCase):
    def test_indeterminate_coverage_stays_unknown_and_live_delivery_is_counted(self):
        with tempfile.TemporaryDirectory() as temp:
            arithmetic = Path(temp) / 'arithmetic'
            bv = Path(temp) / 'bv'
            arithmetic.mkdir()
            bv.mkdir()
            (arithmetic / 'prediction.json').write_text(json.dumps({
                'logic': 'QF_NIA', 'family': 'AProVE', 'native_state': 'TIMEOUT',
                'query_budget_s': 600, 'latest_alert_s': 240, 'provider_calls': 0,
                'prediction': {'state': 'SELECTED', 'at_ns': 90 * SECOND},
            }))
            (arithmetic / 'nomination.json').write_text(json.dumps({
                'logic': 'QF_NIA', 'state': 'SELECTED', 'at_ns': 90 * SECOND, 'provider_calls': 0,
            }))
            clock = {'query_start_ns': SECOND, 'query_deadline_ns': 601 * SECOND}
            (bv / 'report.json').write_text(json.dumps({
                'scope': {'clock': clock}, 'provider_calls': 0, 'solver_actions': 0,
                'live_nomination_published': False,
                'analysis': {'schema': BV_ANALYSIS_SCHEMA,
                             'native_terminal': {'clock': clock, 'state': 'TIMEOUT600'},
                             'cutoff_labels': {f'240:{REPEAT}': 'TIMEOUT600_WITH_INDETERMINATE_NOMINATION'},
                             'policy_nomination_elapsed_ns': {}},
            }))
            result = evaluate([arithmetic, bv])['by_logic']
            self.assertEqual(result['ALL']['by_truth_and_decision']['TIMEOUT'],
                             {'SELECTED': 1, 'NOT_SELECTED': 0, 'UNKNOWN': 1})
            self.assertEqual(result['QF_NIA']['notification_files_N'], 1)
            self.assertEqual(result['QF_BV']['notification_files_N'], 0)

            (arithmetic / 'nomination.json').write_text(json.dumps({
                'logic': 'QF_NIA', 'state': 'SELECTED', 'at_ns': 91 * SECOND, 'provider_calls': 0,
            }))
            with self.assertRaisesRegex(ValueError, 'timestamps disagree'):
                evaluate([arithmetic])
