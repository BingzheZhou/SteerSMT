"""Passive QF_LIA capture-window comparison on one owned native forecast stream."""

from hashlib import sha256
import json
from time import monotonic_ns

from .gate import SECOND, TimeoutNominationGate
from .late_arrival_elapsed_control import LateArrivalControl, MILESTONES_S
from .lia_first_window_catch_up import LiaFirstWindowCatchUp


SCHEMA = "owned_lia_first_fresh_capture_shadow_v1"
HORIZONS = (240, 360)
WIDTHS = ("fixed5", "fixed15", "first_window_catch_up")
ARM_CUTOFF = {"score025": .25, "score035": .35, "score045": .45, "frame_clock": .45}
MAX_FRAME = 2304


def capture_window(mode, age_ns):
    """Identify the half-open capture window from the actual clock."""
    width = 5 if mode == "fixed5" else 15
    for slot in MILESTONES_S:
        end = 200 if mode == "first_window_catch_up" and slot == 120 else slot + width
        if slot * SECOND <= age_ns < end * SECOND:
            return slot
    return None


def make_forecast_tail(base, *, now_ns=monotonic_ns):
    """Reuse the owned ForecastTail stderr iterator, custody, and scan lifecycle."""

    class ValidatedVote(TimeoutNominationGate):
        def __init__(self, query, confirmation_s):
            super().__init__(query, confirmation_s=confirmation_s, min_age_s=120)
            self.observation = None

        def observe(self, sample, witness, *, predict):
            def check(progress, age):
                score = predict(progress, age)
                self.observation = sample, witness, score
                return score

            return super().observe(sample, witness, predict=check)

    class FirstFreshTail(base):
        def __init__(self, path, capture, gate_mod, observer, predict, logic, confirmation_s, **kwargs):
            if logic != "QF_LIA" or confirmation_s not in (15, 30):
                raise ValueError("Expected frozen LIA confirmation contract")
            self.rules = {}
            super().__init__(path, capture, gate_mod, observer, predict, logic, confirmation_s, **kwargs)
            self.confirmation_s = confirmation_s
            self.received = {}
            self.captures = {width: {} for width in WIDTHS}
            self.warnings = {}
            self.window_frames = []
            for width in WIDTHS:
                rule = LiaFirstWindowCatchUp if width == "first_window_catch_up" else LateArrivalControl
                for arm, cutoff in ARM_CUTOFF.items():
                    self.rules[width, arm] = rule(self.gate.query, confirmation_s=confirmation_s, cutoff=cutoff)

        def disable(self, reason):
            super().disable(reason)
            for rule in self.rules.values():
                rule.gate.close(self.gate.query)

        def _receive(self):
            lines = super()._receive()
            if lines:
                received = now_ns()
                for line in lines:
                    self.received.setdefault(line, received)
            return lines

        def _dispatch(self, line, witness):
            if not line.endswith(b"\n") or len(line) > MAX_FRAME:
                raise ValueError("Expected one complete native vector")
            row = json.loads(line[len(self.observer.PREFIX):], object_pairs_hook=self.observer.unique_fields)
            if type(row) is not dict or row.keys() != self.observer.FIELDS:
                raise ValueError("Unexpected native vector fields")
            slot, capture, ready = (row[key] for key in ("nominal_s", "capture_ns", "ready_ns"))
            received = self.received[line]
            if (any(type(value) is not int for value in (slot, capture, ready, received))
                    or not 30 <= slot <= 360 or slot % 5
                    or not (self.origin + slot * SECOND <= capture < self.origin + (slot + 5) * SECOND)
                    or not capture <= ready <= received):
                raise ValueError("Native bin, capture, or receipt clock mismatch")
            windows = {width: capture_window(width, capture - self.origin) for width in WIDTHS}
            if all(window is None for window in windows.values()):
                del self.received[line]
                return True
            if received > witness["scan_before_ns"]:
                return False
            if slot in self.slots or (self.last_ready is not None and ready <= self.last_ready):
                raise ValueError("Duplicate or reordered native frame")
            del self.received[line]
            self.slots.add(slot)
            self.last_ready = ready
            self.counts["complete_frames_N"] += 1
            if self.first_complete_ready is None:
                self.first_complete_ready = ready

            event = {
                "native_bin_s": slot, "frame_sha256": sha256(line).hexdigest(),
                "capture_elapsed_ns": capture - self.origin, "ready_elapsed_ns": ready - self.origin,
                "received_elapsed_ns": received - self.origin,
            }
            publisher = row["publisher_pid"]
            if not self.owned(publisher, self.capture.root):
                self.counts["unowned_publisher_frames_N"] += 1
                self.window_frames.append({**event, "state": "PUBLISHER_UNVERIFIED"})
                return True
            self.counts["owned_publisher_frames_N"] += 1
            vote = ValidatedVote(self.gate.query, self.confirmation_s)
            self.observer.observe_frame(line, witness, gate=vote, expected_root=self.capture.root,
                                         job_id=self.capture.job["job_id"], profile=self.capture.profile,
                                         logic=self.logic, predict=self._progress)
            if vote.observation is None:
                self.counts["unscored_owned_frames_N"] += 1
                self.window_frames.append({**event, "state": "NO_FRESH_VALID_OWNED_WITNESS"})
                return True

            sample, live, score = vote.observation
            evaluated = now_ns()
            if not live.checked_live_ns <= evaluated:
                raise ValueError("Original witness is in the future")
            if self.first_scored_ready is None:
                self.first_scored_ready = ready
            self.window_frames.append({
                **event, "state": "SCORED", "score": score,
                "scan_elapsed_ns": live.scan_started_ns - self.origin,
                "open_elapsed_ns": live.checked_live_ns - self.origin,
                "evaluated_elapsed_ns": evaluated - self.origin,
            })
            for width, window in windows.items():
                if window is None or window in self.captures[width]:
                    continue
                self.captures[width][window] = slot
                for arm in ARM_CUTOFF:
                    value = 1.0 if arm == "frame_clock" else score
                    key = width, arm
                    rule = self.rules[key]
                    nominated = rule.observe(sample, live, predict=lambda _progress, _elapsed: value)
                    if nominated is None:
                        continue
                    # Read the observer clock after both the witness and the actual decision.
                    decided = now_ns()
                    if decided < evaluated:
                        raise ValueError("Decision clock moved backward")
                    self.warnings[key] = {
                        "first_high_elapsed_ns": nominated.first_high_ns - self.origin,
                        "open_confirm_elapsed_ns": nominated.confirmed_high_ns - self.origin,
                        "decision_elapsed_ns": decided - self.origin,
                        "confirming_native_bin_s": slot,
                        "confirming_frame_sha256": event["frame_sha256"],
                        "fits_horizons_s": [h for h in HORIZONS if decided <= self.origin + h * SECOND],
                        "remaining_at_decision_ns": nominated.original_deadline_ns - decided,
                    }
            return True

        def write_live(self):
            # This passive diagnostic exports scalar evidence only when its owner requests a report.
            return None

        def report(self):
            summary = super().report()
            return {
                **summary,
                "schema": SCHEMA,
                "confirmation_s": self.confirmation_s,
                "captures_by_window_start_s": self.captures,
                "frames": self.window_frames,
                "warnings": {
                    width: {arm: self.warnings.get((width, arm)) for arm in ARM_CUTOFF}
                    for width in WIDTHS
                },
                "unobserved_windows_remain_unknown": True,
            }

    return FirstFreshTail
