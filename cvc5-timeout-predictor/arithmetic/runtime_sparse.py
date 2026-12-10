"""Sparse nominal decision slots over the authenticated v6 native stream."""

import json

from .runtime_v6 import ForecastTail, MAX_FRAME


class SparseForecastTail(ForecastTail):
    eligible_slots = ()
    policy_sha = ""
    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self.scored_slots = []
        self.invalid_slots = []
        self.post_confirmation_slots = []
        self.seen_decision_slots = []
        self.excluded_dense_frames = 0
        self.unclassified_frames = 0
        self.repeated_or_reordered_frames = 0
        self.pending_high_slot = None
        self.confirmed_slots = None

    def _dispatch(self, line, witness):
        try:
            if len(line) > MAX_FRAME:
                raise ValueError("Native frame length")
            row = json.loads(line[len(self.observer.PREFIX):], object_pairs_hook=self.observer.unique_fields)
            slot = row["nominal_s"]
            if type(slot) is not int or not 30 <= slot <= 360 or slot % 5:
                raise ValueError("Native slot type or bounds")
        except (ValueError, TypeError, KeyError, UnicodeError):
            self.unclassified_frames += 1
            return True
        if slot not in self.eligible_slots:
            self.excluded_dense_frames += 1
            return True
        if self.seen_decision_slots and slot <= self.seen_decision_slots[-1]:
            self.repeated_or_reordered_frames += 1
            return True

        scores_before = self.counts["scored_frames_N"]
        try:
            if not super()._dispatch(line, witness):
                return False
        except (ValueError, TypeError, KeyError):
            # This expected nominal slot arrived, but its observation could
            # not be admitted. A later frame cannot replace the missing sample.
            pass
        self.seen_decision_slots.append(slot)
        if self.confirmed_slots is not None:
            self.post_confirmation_slots.append(slot)
        elif self.counts["scored_frames_N"] == scores_before:
            self.invalid_slots.append(slot)
            self.gate.first_high_ns = None
            self.pending_high_slot = None
        else:
            self.scored_slots.append(slot)
            if self.nomination is not None and self.confirmed_slots is None:
                self.confirmed_slots = [self.pending_high_slot, slot]
            elif self.gate.first_high_ns is None:
                self.pending_high_slot = None
            elif self.pending_high_slot is None:
                self.pending_high_slot = slot
        return True

    def report(self):
        return {**super().report(), "sparse_policy_sha256": self.policy_sha,
                "eligible_nominal_slots_s": list(self.eligible_slots),
                "seen_nominal_slots_s": self.seen_decision_slots[:],
                "scored_nominal_slots_s": self.scored_slots[:],
                "invalid_nominal_slots_s": self.invalid_slots[:],
                "post_confirmation_nominal_slots_s": self.post_confirmation_slots[:],
                "confirmed_nominal_slots_s": self.confirmed_slots,
                "excluded_dense_frames_N": self.excluded_dense_frames,
                "unclassified_frames_N": self.unclassified_frames,
                "repeated_or_reordered_frames_N": self.repeated_or_reordered_frames}
