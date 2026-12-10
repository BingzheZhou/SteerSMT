"""Exercise Repeat25 using credentialled datagrams and a synthetic same-root clock."""

from contextlib import contextmanager
from pathlib import Path
import json
import os
import socket
import tempfile
import time
from types import SimpleNamespace
from unittest.mock import patch

from .cutoff_reducer import scope_sha256
from .linked_terminal_analyzer import POLICY_SCHEMA, STDOUT_SCHEMA, analyze_linked_run, authenticated_controls
from .observer import BV_PHASE, NS, REPEAT, OwnedPhaseAckTap
from .runner import drain_control, publish_nomination
from .stdout_capture import owned_process
from .terminal_prefix import TERMINAL, terminal_seal


@contextmanager
def collector(eligible=True, live_stdout=True):
    pid = os.getpid()
    proc = owned_process(pid)
    root = {key: proc[key] for key in ("pid", "start_ticks", "uid", "euid")}
    start = time.monotonic_ns() - 120 * NS
    clock = {"clock": "CLOCK_MONOTONIC", "query_start_ns": start,
             "query_deadline_ns": start + 600 * NS, "query_budget_ns": 600 * NS}
    current = start

    def next_ns():
        nonlocal current
        current += 1
        return current

    def admit(candidate, when):
        return eligible and candidate == root and start <= when <= next_ns()

    with patch.object(time, "monotonic_ns", next_ns):
        tap = OwnedPhaseAckTap(admit_owned_root=admit)
        tap.read_owned = owned_process
        capture = SimpleNamespace(root=root, disabled=False, last_negative=None)
        supervisor = SimpleNamespace(job={"query_clock": clock}, stdout_capture=capture)
        tap.init(supervisor)

        def scan(force):
            assert force
            if live_stdout:
                capture.last_negative = {
                    **clock, "root_handle": root, "event": "negative_complete_stdout_snapshot",
                    "scan_before_ns": next_ns(), "read_complete_ns": next_ns(),
                    "root_observation_before_ns": next_ns(), "root_observation_after_ns": next_ns(),
                    "owned_root_live_after_scan": True, "root_PID_start_UID_match": True,
                    "complete_prefix_scan": True, "append_only_verified": True,
                    "partial_terminal_candidate": False,
                }

        capture.scan = scan

        def deliver(age, sequence, generation=1, receive_age=None):
            nonlocal current
            end = start + age * NS
            observed = end + 1
            current = observed + 1000 if receive_age is None else start + receive_age * NS
            frame = {
                "v": 1, "frontend": BV_PHASE, "pid": pid, "context": 1, "origin_ns": start,
                "end_ns": end, "observed_ns": observed, "conflicts_total": 12000,
                "reference_conflicts": 100, "recent_conflicts": 60, "restarts_total": 1,
                "recent_max_level": 20, "current_level": 2, "eligible": False,
                "structure_generation": generation, "coverage_stream": 1, "coverage_seq": sequence,
            }
            tap.sender.send(json.dumps(frame).encode())
            tap.drain(supervisor, {pid: root})

        try:
            yield tap, deliver, root, clock, admit
        finally:
            tap.close()


def check_terminal_before_attachment():
    credentials = (os.getpid(), os.getuid(), os.getgid())
    pid = credentials[0]
    start = time.monotonic_ns()
    packet = {"v": 1, "control": "bv_direct_registry", "event": TERMINAL, "pid": pid, "tid": pid,
              "query_start_ns": start, "observed_ns": time.monotonic_ns(), "lifetime_high": 0,
              "no_active_attachment": True, "route_success": True}
    scope = {"clock": {"query_start_ns": start}, "root_handle": {"pid": pid}}
    receiver, sender = socket.socketpair(socket.AF_UNIX, socket.SOCK_DGRAM)
    with receiver, sender:
        receiver.setsockopt(socket.SOL_SOCKET, socket.SO_PASSCRED, 1)
        receiver.setblocking(False)
        sender.send(json.dumps(packet).encode())
        records = []
        assert drain_control(receiver, credentials, start, records) is False
        assert authenticated_controls(scope, records) == [packet]
        assert not terminal_seal(packet, pid, start, records[0]["received_ns"])
        assert terminal_seal({**packet, "lifetime_high": 1}, pid, start, records[0]["received_ns"])
        sender.send(json.dumps({**packet, "lifetime_high": -1}).encode())
        try:
            drain_control(receiver, credentials, start, records)
        except ValueError as error:
            assert str(error) == "Malformed or unbounded native control evidence"
        else:
            raise AssertionError("A negative lifetime was accepted")
        assert len(records) == 1


def check_independent_native_terminal():
    root = {"pid": 100, "start_ticks": "1", "uid": 1000, "euid": 1000}
    start = NS
    clock = {"query_start_ns": start, "query_deadline_ns": start + 600 * NS}
    scope = {"root_handle": root, "clock": clock, "launch_sha256": "1" * 64,
             "build_sha256": "2" * 64, "input_sha256": "3" * 64}
    authority = {"scope_sha256": scope_sha256(scope), "launch_root_verified": True,
                 "continuous_original_ownership_verified": True, "owned_channels_verified": True,
                 "sole_eligible_producer_inventory_verified": True}
    capture_clock = {**clock, "clock": "CLOCK_MONOTONIC", "query_budget_ns": 600 * NS}
    evidence = {"schema": STDOUT_SCHEMA, "host_profile_sha256": scope["launch_sha256"],
                "root_handle": root, "job_id": "terminal-smoke"}
    answer = {"event": "terminal_line_first_observation", "value": "sat", "solver_generation_ns": None,
              "stdout_offset_end": 4, "observation_before_ns": start + 300 * NS,
              "first_observation_upper_bound_ns": start + 300 * NS}
    capture = {**evidence, "clock": capture_clock, "errors": [], "final_complete_prefix_scan": True,
               "first_seen_is_upper_bound_only": True, "root_alive_alone_is_query_open": False,
               "sat_unsat_lines": 1, "unknown_lines": 0, "error_lines": 0, "stdout_bytes_scanned": 4,
               "first_sat_unsat_observation": answer}
    opened = start + 100 * NS
    witness = {**evidence, **capture_clock, "event": "negative_complete_stdout_snapshot",
               "scan_before_ns": opened, "read_complete_ns": opened,
               "root_observation_before_ns": opened, "root_observation_after_ns": opened,
               "append_only_verified": True, "complete_prefix_scan": True, "owned_root_live_after_scan": True,
               "root_PID_start_UID_match": True, "partial_terminal_candidate": False,
               "stdout_offset_end": 0, "stdout_size": 0}
    policy = {"schema": POLICY_SCHEMA, "observer_enabled": True, "clock": clock, "root_handle": root,
              "root_identity_conflict": False, "provider_calls": 0, "solver_actions": 0,
              "native": {REPEAT: {"actual_open_elapsed_ns": 100 * NS, "remaining_budget_ns": 500 * NS,
                                  "private_root_witness": witness}}}
    route = {"control": "bv_direct_registry", "event": "driver_direct_qfbv", "v": 1,
             "pid": root["pid"], "tid": root["pid"], "query_start_ns": start, "observed_ns": start,
             "eager": True, "cadical": True, "api0": True, "native_portfolio_worker_N": 0}
    controls = [{"packet": route, "received_ns": start}]
    horizon_rule = f"240:{REPEAT}"

    def analysis(grants, packets=controls, stdout=capture):
        return analyze_linked_run(scope, stdout, 10, {}, packets, authority=grants,
                                  cutoff_witnesses={}, policy=policy)

    accepted = analysis(authority)
    assert accepted["cutoff_labels"][horizon_rule] == "NATURAL_SOLVE_NOMINATED"
    for unauthenticated in (
        analysis({**authority, "owned_channels_verified": False}),
        analysis({**authority, "sole_eligible_producer_inventory_verified": False}, []),
        analysis(authority, [{"packet": route, "received_ns": start - 1}]),
    ):
        assert unauthenticated["native_terminal"] == accepted["native_terminal"]
        assert unauthenticated["cutoff_labels"][horizon_rule] == "NATURAL_SOLVE_WITH_INDETERMINATE_NOMINATION"
    early_answer = {**answer, "observation_before_ns": start + 10 * NS,
                    "first_observation_upper_bound_ns": start + 10 * NS}
    early = analysis({**authority, "owned_channels_verified": False}, stdout={**capture, "first_sat_unsat_observation": early_answer})
    assert early["cutoff_labels"][horizon_rule] == "NATURAL_SOLVE_BEFORE_RULE_ENTRY"
    assert analysis({**authority, "launch_root_verified": False})["native_terminal"]["state"] == "UNKNOWN"
    assert analysis(authority, stdout={**capture, "root_handle": {**root, "start_ticks": "2"}})["native_terminal"]["state"] == "UNKNOWN"


def main():
    check_terminal_before_attachment()
    check_independent_native_terminal()
    with collector() as (tap, deliver, root, clock, admit):
        deliver(70, 1)
        assert not tap.nominations
        deliver(95, 2)
        assert set(tap.nominations) == {REPEAT}
        assert len(tap.coverage_input(240, policy=REPEAT)["acknowledgments"]) == 2
        with tempfile.TemporaryDirectory(dir=Path(__file__).resolve().parent) as output:
            folder = Path(output)
            assert publish_nomination(folder, tap, root, clock, admit)
            observed = json.loads((folder / "nomination.json").read_bytes())
            assert observed["policy"] == REPEAT and observed["solver_actions"] == observed["provider_calls"] == 0
            assert 95 * NS < observed["observed_open_elapsed_ns"] < 96 * NS
            assert observed["expires_monotonic_ns"] == clock["query_start_ns"] + 240 * NS
            pending = folder / "rejected"
            pending.mkdir()
            with patch.object(tap.capture, "scan") as stale_scan:
                assert not publish_nomination(pending, tap, root, clock, admit)
                stale_scan.assert_called_once_with(force=True)
            admissions = [True, False]
            assert not publish_nomination(pending, tap, root, clock, lambda *_: admissions.pop(0))
            assert not admissions
            expiry = observed["expires_monotonic_ns"]
            live_clock = time.monotonic_ns
            flushed = False

            def flush(_fd):
                nonlocal flushed
                flushed = True

            def time_of_publication():
                return expiry + 1 if flushed else live_clock()

            with patch.object(os, "fsync", flush), patch.object(time, "monotonic_ns", time_of_publication):
                assert not publish_nomination(pending, tap, root, clock, admit)
            assert flushed and not list(pending.iterdir())
    with collector(eligible=False) as (tap, deliver, *_):
        deliver(70, 1)
        deliver(95, 2)
        assert not tap.nominations and not tap.coverage_input(240, policy=REPEAT)["acknowledgments"]
    with collector(live_stdout=False) as (tap, deliver, *_):
        deliver(70, 1)
        deliver(95, 2)
        assert not tap.nominations and len(tap.coverage_input(240, policy=REPEAT)["acknowledgments"]) == 1
    with collector() as (tap, deliver, *_):
        deliver(70, 1)
        deliver(95, 2, generation=2)
        assert not tap.nominations
        deliver(119, 3, generation=2, receive_age=121)
        assert not tap.nominations
        assert tap.coverage_input(240, policy=REPEAT)["phase_rejections"] == {"stale_phase_frame": 1}
    print("Repeat25 smoke passed")


if __name__ == "__main__":
    main()
