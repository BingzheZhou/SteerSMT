"""Owned stderr reader and scalar-only v6 shadow projection."""

import json
import os
from pathlib import Path
import stat


MAX_STREAM = 8 * 1024 ** 2
MAX_FRAME = 2304
MAX_PENDING = 96
NS_V6 = 10 ** 9


def process_info(pid):
    path = Path("/proc") / str(pid) / "stat"
    try:
        if path.stat().st_uid != os.getuid():
            return None
        fields = path.read_text().rsplit(") ", 1)[1].split()
        return fields[0], int(fields[1]), fields[19]
    except (OSError, ValueError, IndexError):
        return None


def publisher_owned(pid, root, *, read=process_info):
    if type(pid) is not int or pid <= 0:
        return False
    origin = read(pid)
    if origin is None or origin[0] in ("X", "Z"):
        return False
    current = pid
    for _ in range(64):
        state = read(current)
        if state is None or state[0] in ("X", "Z"):
            return False
        if current == root["pid"]:
            repeated = read(pid)
            return (state[2] == str(root["start_ticks"]) and repeated is not None
                    and repeated[0] not in ("X", "Z") and repeated[1:] == origin[1:])
        parent = state[1]
        if parent <= 1 or parent == current:
            return False
        current = parent
    return False


class ForecastTail:
    """Score complete native frames only while one authentic original stays open."""

    def __init__(self, path, capture, gate_mod, observer, predict, logic, confirmation_s, *, owned=publisher_owned):
        self.scope = path
        self.capture = capture
        self.observer = observer
        self.predict = predict
        self.logic = logic
        self.owned = owned
        self.nomination = None
        self.first_complete_ready = None
        self.last_complete_score = None
        self.first_scored_ready = None
        self.last_ready = None
        self.last_scan = -1
        self.fault = None
        self.fd = None
        self.offset = 0
        self.partial = b""
        self.pending = []
        self.slots = set()
        self.counts = {"complete_frames_N": 0, "owned_publisher_frames_N": 0,
                       "scored_frames_N": 0, "unscored_owned_frames_N": 0, "unowned_publisher_frames_N": 0}
        self.origin = capture.time["query_start_ns"]
        self.gate = gate_mod.TimeoutNominationGate(
            gate_mod.QueryIdentity(capture.pid, int(capture.root["start_ticks"]), self.origin),
            confirmation_s=confirmation_s, cutoff=0.45, min_age_s=30, last_nomination_s=360)
        try:
            file_path = path / "stderr.txt"
            fd = os.open(file_path, os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC | os.O_NONBLOCK)
            info = os.fstat(fd)
            if (not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid()
                    or not os.path.samestat(info, os.stat(file_path, follow_symlinks=False))):
                os.close(fd)
                raise ValueError("Invalid private stderr stream")
            self.fd = fd
        except (OSError, ValueError):
            self.disable("STDERR_IDENTITY")

    def disable(self, reason):
        if self.fault is None:
            self.fault = reason
        self.gate.close(self.gate.query)

    def _progress(self, values, actual_capture_s):
        result = self.predict(values, actual_capture_s)
        self.counts["scored_frames_N"] += 1
        self.last_complete_score = result
        return result

    def _receive(self):
        stat_now = os.fstat(self.fd)
        located = os.stat(self.scope / "stderr.txt", follow_symlinks=False)
        if (not os.path.samestat(stat_now, located) or not self.offset <= stat_now.st_size <= MAX_STREAM):
            raise ValueError("Private stream is replaced, truncated or oversized")
        if self.offset == stat_now.st_size:
            return []
        tail = os.pread(self.fd, min(65536, stat_now.st_size - self.offset), self.offset)
        if not tail:
            raise ValueError("Unexpected empty read")
        self.offset += len(tail)
        lines = (self.partial + tail).split(b"\n")
        self.partial = lines.pop()
        if len(self.partial) > 65536:
            raise ValueError("Private stderr partial line overflow")
        return [line + b"\n" for line in lines if line.startswith(self.observer.PREFIX)]

    def _dispatch(self, line, witness):
        if len(line) > MAX_FRAME:
            raise ValueError("Unexpected native frame length")
        row = json.loads(line[len(self.observer.PREFIX):], object_pairs_hook=self.observer.unique_fields)
        if type(row) is not dict or set(row) != self.observer.FIELDS:
            raise ValueError("Unexpected native frame fields")
        ready, slot, publisher = (row[key] for key in ("ready_ns", "nominal_s", "publisher_pid"))
        if (type(ready) is not int or type(slot) is not int or not 30 <= slot <= 360 or slot % 5
                or not self.origin + 30 * NS_V6 <= ready <= self.origin + 360 * NS_V6):
            raise ValueError("Invalid native slot")
        if ready > witness["scan_before_ns"]:
            if ready > self.origin + 360 * NS_V6 or ready > witness["scan_before_ns"] + NS_V6:
                raise ValueError("Native readiness outside current window")
            return False
        if slot in self.slots or (self.last_ready is not None and ready <= self.last_ready):
            raise ValueError("Duplicate or reordered native capture")
        self.slots.add(slot)
        self.last_ready = ready
        if self.first_complete_ready is None:
            self.first_complete_ready = ready
        self.counts["complete_frames_N"] += 1
        if not self.owned(publisher, self.capture.root):
            self.counts["unowned_publisher_frames_N"] += 1
            self.gate.first_high_ns = None
            return True
        self.counts["owned_publisher_frames_N"] += 1
        before = self.counts["scored_frames_N"]
        try:
            nomination = self.observer.observe_frame(
                line, witness, gate=self.gate, expected_root=self.capture.root,
                job_id=self.capture.job["job_id"], profile=self.capture.profile,
                logic=self.logic, predict=self._progress)
        finally:
            if self.counts["scored_frames_N"] == before:
                self.counts["unscored_owned_frames_N"] += 1
            elif self.first_scored_ready is None:
                self.first_scored_ready = ready
        if nomination is not None:
            self.nomination = {
                "first_high_elapsed_ns": nomination.first_high_ns - self.origin,
                "confirmed_high_elapsed_ns": nomination.confirmed_high_ns - self.origin,
                "capture_elapsed_ns": nomination.capture_ns - self.origin,
                "readiness_elapsed_ns": ready - self.origin,
                "score": nomination.score,
                "root_open_witness_bound": True,
                "publisher_descends_from_original": True,
            }
        return True

    def write_live(self):
        # Each slot file is append-only in the owned case directory. The
        # remote reader reads only completed bounded JSON metadata.
        position = self.counts["complete_frames_N"]
        target = self.scope / ("forecast_v6_scalar_%03d.json" % position)
        if target.exists():
            return
        data = (json.dumps(self.report(), sort_keys=True, separators=(",", ":"), allow_nan=False) + "\n").encode("ascii")
        temp = self.scope / ".forecast_v6_scalar_pending"
        with temp.open("xb") as output:
            output.write(data)
            output.flush()
            os.fchmod(output.fileno(), 0o400)
        os.replace(temp, target)

    def scan(self, witness):
        if self.fault or self.fd is None or not witness:
            return
        elapsed = witness.get("scan_before_ns", -1)
        previous = self.last_scan
        if type(elapsed) is not int or elapsed <= previous:
            return
        self.last_scan = elapsed
        if elapsed > self.origin + 361 * NS_V6:
            return
        try:
            self.pending.extend(self._receive())
            if len(self.pending) > MAX_PENDING:
                raise ValueError("Native frame queue overflow")
            processed = self.counts["complete_frames_N"]
            while self.pending and self._dispatch(self.pending[0], witness):
                self.pending.pop(0)
            if self.counts["complete_frames_N"] != processed:
                self.write_live()
        except (OSError, ValueError, KeyError, TypeError):
            self.disable("NATIVE_FRAME_OR_CUSTODY")

    def report(self):
        return {"schema": "owned_timeout_nomination_v6_scalar_v1", **self.counts,
                "initial_complete_ready_elapsed_ns": None if self.first_complete_ready is None
                else self.first_complete_ready - self.origin,
                "initial_scored_ready_elapsed_ns": None if self.first_scored_ready is None
                else self.first_scored_ready - self.origin,
                "nomination": self.nomination, "observer_fault": self.fault,
                "provider_calls": 0, "solver_actions": 0}

    def finish(self):
        if self.fd is not None:
            os.close(self.fd)
            self.fd = None


def install_forecast_capture(phase, make_popen, modules, gate_mod, observer, predict, expected, confirmation_s):
    current = phase.run_case
    original_supervisor = phase.diagnostic_supervisor
    original_subprocess = phase.subprocess
    native = modules["native"]
    base_capture = modules["stdout_capture"].StdoutCapture
    original_capture = native.StdoutCapture

    def run_case(case, folder, plan_ref, scope, fixed, received, tool):
        need(case["id"] == expected["id"] and case["logic"] == expected["logic"]
             and case["public_ordinal"] == expected["index"] and case["paper_arm"] == "FORECAST_V6_API0"
             and received is modules, "Exact once-owned public v6 input")

        class LiveCapture(base_capture):
            def __init__(self, job, directory, *args, **kwargs):
                self.forecast_tail = None
                super().__init__(job, directory, *args, **kwargs)
                if not self.disabled:
                    self.forecast_tail = ForecastTail(Path(directory), self, gate_mod, observer, predict,
                                                      expected["logic"], confirmation_s)

            def scan(self, *, force=False, final=False):
                result = super().scan(force=force, final=final)
                if not self.disabled and not final and self.forecast_tail is not None:
                    self.forecast_tail.scan(self.last_negative)
                return result

            def finish(self):
                try:
                    return super().finish()
                finally:
                    if self.forecast_tail is not None:
                        self.forecast_tail.finish()

        def supervisor(base):
            class ScalarSupervisor(original_supervisor(base)):
                def cleanup(self):
                    result = super().cleanup()
                    capture = getattr(self, "stdout_capture", None)
                    tail = getattr(capture, "forecast_tail", None)
                    result["forecast_v6"] = tail.report() if tail is not None else {
                        "schema": "owned_timeout_nomination_v6_scalar_v1", "observer_fault": "NO_OWNED_STDOUT_CAPTURE",
                        "nomination": None, "provider_calls": 0, "solver_actions": 0,
                    }
                    return result
            return ScalarSupervisor

        native.StdoutCapture = LiveCapture
        phase.diagnostic_supervisor = supervisor
        phase.subprocess = make_popen()
        try:
            return current(case, folder, plan_ref, scope, fixed, modules, tool)
        finally:
            phase.diagnostic_supervisor = original_supervisor
            phase.subprocess = original_subprocess
            native.StdoutCapture = original_capture
    phase.run_case = run_case
