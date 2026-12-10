"""Unchanged common-clock witness and closure definitions from pinned donors."""

NS = 10**9

WAIT = 30 * NS

LAST = 390 * NS

SECOND = 10**9

OPEN_FLAGS = ('complete_prefix_scan', 'append_only_verified', 'root_PID_start_UID_match',
              'owned_root_live_after_scan')

def require(ok, reason):
    if not ok:
        raise ValueError(reason)

class Grace:
    def __init__(self, capture, established_open):
        self.capture = capture
        self.established_open = established_open
        self.t0 = capture.time["query_start_ns"]
        self.due = self.result = None

    def schedule(self, nomination):
        if nomination is not None and self.due is None:
            age = nomination["confirmed_high_elapsed_ns"]
            require(type(age) is int and 0 <= age <= LAST - WAIT, "Allow the full 30s same-root recheck")
            self.due = self.t0 + age + WAIT

    def need_scan(self, now):
        return self.result is None and self.due is not None and self.due <= now <= min(self.due + NS, self.t0 + LAST)

    def accept(self, item):
        if self.due is not None and self.result is None:
            accepted = self.established_open(self.capture, item, self.due, min(self.due + NS, self.t0 + LAST))
            if accepted is not None:
                self.result = {**accepted, "due_elapsed_ns": self.due - self.t0,
                               "selected_elapsed_ns": accepted["verified_open_ns"] - self.t0}

    def report(self):
        return {"score_grace_due_elapsed_ns": self.due - self.t0 if self.due is not None else None,
                "score_grace_recheck": self.result}

def established_open(capture, item, due, latest):
    if not item or capture.disabled or not capture.root:
        return None
    begin, end = item.get('scan_before_ns'), item.get('root_observation_after_ns')
    if (item.get('root_handle') != capture.root or item.get('event') != 'negative_complete_stdout_snapshot'
            or item.get('job_id') != capture.job['job_id'] or item.get('host_profile_sha256') != capture.profile
            or any(item.get(key) != value for key, value in capture.time.items())
            or not all(item.get(name) is True for name in OPEN_FLAGS) or item.get('partial_terminal_candidate') is not False
            or not (type(begin) is int and type(end) is int and due <= begin <= end <= latest)):
        return None
    return {'root_handle': item['root_handle'], 'scan_before_ns': begin, 'verified_open_ns': end}

def validate_terminal(job, start, done, manifest):
    metrics = done["metrics"]
    cap = metrics["stdout_capture"]
    clock = job["job"]["query_clock"]
    origin, deadline = clock["query_start_ns"], clock["query_deadline_ns"]
    require(clock == done["query_clock"] == cap["clock"] and deadline - origin == 600 * SECOND
            and job["environment"]["CVC5_LLM_ENABLE"] == "0"
            and job["environment"]["STEERSMT_QUERY_BUDGET_SEC"] == "600"
            and job["environment"]["CVC5_STEER_TIMEOUT_FORECAST_V6"] == "1"
            and job["native_argv"].count("--tlimit-per=600000") == 1
            and job["native_argv"].count("--portfolio-jobs=16") == 1
            and job["provider_calls"] == done["provider_calls"] == 0
            and start["start_ns"] == origin and cap["root_handle"]["pid"] == start["pid"]
            and str(cap["root_handle"]["start_ticks"]) == str(start["start_ticks"])
            and cap["job_id"] == job["job"]["job_id"] and cap["host_profile_sha256"] == job["job"]["host_profile_sha256"]
            and metrics["cleanup_complete"] is True and manifest["descendants"] == []
            and manifest["worker"] == job["worker_handle"]
            and metrics["worker_effective_cpu_ids"] == job["job"]["actual_cpu_ids"],
            "Independently closed native owner, 600s query, and same-root retained affinity")
    state, answer, bound = "INDETERMINATE", None, None
    first, checkpoint = cap["first_sat_unsat_observation"], cap["deadline_negative_snapshot"]
    counts = cap["sat_unsat_lines"], cap["unknown_lines"], cap["error_lines"]
    if cap["errors"] == [] and cap["final_complete_prefix_scan"] is True:
        if done["outcome"] == "COMPLETED" and done["returncode"] == 0 and counts == (1, 0, 0) and first:
            limit = max(done["native_decision_observed_ns"], first["first_observation_upper_bound_ns"])
            if origin <= limit <= deadline and first["value"] in ("sat", "unsat"):
                state, answer, bound = "SOLVED", first["value"], limit - origin
        if done["outcome"] == "TIMEOUT" and counts == (0, 0, 0) and checkpoint:
            booleans = ("complete_prefix_scan", "append_only_verified", "root_PID_start_UID_match", "owned_root_live_after_scan")
            if (checkpoint["scan_before_ns"] >= deadline and checkpoint["root_handle"] == cap["root_handle"]
                    and all(checkpoint[x] is True for x in booleans) and checkpoint["partial_terminal_candidate"] is False):
                state = "TIMEOUT"
    return {"closed": True, "state": state, "native_outcome": done["outcome"], "verdict": answer,
            "solve_upper_elapsed_ns": bound, "original_query_start_ns": origin, "original_deadline_ns": deadline,
            "timeout_label": state == "TIMEOUT" if state != "INDETERMINATE" else None,
            "tree_CPU_ns": metrics["cpu_usage_nsec"], "cleanup_complete": True}
