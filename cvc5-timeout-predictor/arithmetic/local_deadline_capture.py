"""Capture a public diagnostic's deadline independently of resource sampling."""

from threading import Event, Lock, Thread


def with_deadline_witness(base):
    """Keep one journal and serialize its two potential writers."""

    class DeadlineCapture(base):
        def __init__(self, *args, **kwargs):
            self.scan_lock = Lock()
            self.stop_deadline = Event()
            self.deadline_thread = None
            self.deadline_wake_ns = None
            self.independent_deadline_negative = None
            super().__init__(*args, **kwargs)
            if not self.disabled and self.root is not None:
                self.deadline_thread = Thread(target=self._capture_deadline, name="stdout deadline")
                self.deadline_thread.start()

        def _capture_deadline(self):
            deadline = self.time["query_deadline_ns"]
            while not self.stop_deadline.is_set():
                now = self.clock()
                if now >= deadline:
                    break
                self.stop_deadline.wait((deadline - now) / 1e9)
            with self.scan_lock:
                if self.stop_deadline.is_set():
                    return
                self.deadline_wake_ns = self.clock()
                previous = self.deadline_negative
                # This thread only reads existing stdout. Calling the raw
                # capture also avoids running any forecast from this thread.
                super().scan(force=True)
                if self.deadline_negative is not previous:
                    self.independent_deadline_negative = self.deadline_negative

        def scan(self, *, force=False, final=False):
            with self.scan_lock:
                return super().scan(force=force, final=final)

        def finish(self):
            self.stop_deadline.set()
            if self.deadline_thread is not None:
                self.deadline_thread.join()
            result = super().finish()
            result["independent_deadline_observer"] = {
                "woke_ns": self.deadline_wake_ns,
                "negative_snapshot": self.independent_deadline_negative,
            }
            return result

    return DeadlineCapture


def after_deadline_unknown(job, done, previous):
    """Recognize a later unknown only after proving an empty cutoff snapshot.

    The ordinary closed-run validation must already have verified ownership,
    the clock, resource profile and complete cleanup. An unknown or partial
    SMT response observed at the deadline still cannot become a timeout.
    """
    capture = done["metrics"]["stdout_capture"]
    observer = capture.get("independent_deadline_observer", {})
    checkpoint = observer.get("negative_snapshot")
    first = capture["first_unknown_observation"]
    if not (previous["state"] == "INDETERMINATE" and done["outcome"] == "TIMEOUT"
            and done["native_error_present"] is False
            and capture["final_complete_prefix_scan"] and capture["errors"] == []
            and capture["sat_unsat_lines"] == capture["error_lines"] == 0
            and capture["unknown_lines"] == 1 and checkpoint and first):
        return previous
    deadline = job["job"]["query_clock"]["query_deadline_ns"]
    flags = ("complete_prefix_scan", "append_only_verified", "root_PID_start_UID_match",
             "owned_root_live_after_scan")
    ordered = (deadline, observer["woke_ns"], checkpoint["scan_before_ns"],
               checkpoint["read_complete_ns"], checkpoint["root_observation_before_ns"],
               checkpoint["root_observation_after_ns"], first["observation_before_ns"],
               first["first_observation_upper_bound_ns"])
    if (all(type(value) is int for value in ordered) and tuple(sorted(ordered)) == ordered
            and checkpoint["event"] == "negative_complete_stdout_snapshot"
            and checkpoint["root_handle"] == capture["root_handle"]
            and all(checkpoint[key] == capture["clock"][key] for key in capture["clock"])
            and all(checkpoint[key] == capture[key] for key in ("job_id", "host_profile_sha256"))
            and all(checkpoint[key] is True for key in flags)
            and checkpoint["partial_terminal_candidate"] is False
            and checkpoint["stdout_offset_end"] == checkpoint["stdout_size"] == 0
            and first["value"] == "unknown"):
        return {**previous, "state": "TIMEOUT", "timeout_label": True,
                "timeout_evidence": "independent_empty_post_cutoff_snapshot_before_native_unknown"}
    return previous
