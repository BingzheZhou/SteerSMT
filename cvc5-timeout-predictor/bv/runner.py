"""Run one user-supplied QF_BV query with the passive native observer."""

import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import resource
import selectors
import signal
import socket
import struct
import subprocess
from tempfile import NamedTemporaryFile
import time
from types import SimpleNamespace

from .cutoff_reducer import HORIZONS, ROUTE_FLAGS, SECOND, _valid_control, scope_sha256
from .linked_terminal_analyzer import RULE_GROUPS, analyze_linked_run
from .native_prefix_core import packet_identity
from .observer import REPEAT, OwnedPhaseAckTap, channel
from .stdout_capture import StdoutCapture, owned_process, query_clock
from .terminal_prefix import TERMINAL, valid_terminal_control


FLAGS = (
    "-L", "smt2.6", "--no-incremental", "--no-type-checking", "--no-interactive", "--fp-exp",
    "--use-portfolio", "--portfolio-jobs=16", "--tlimit-per=600000",
)
UID_FIELDS = ("pid", "start_ticks", "uid", "euid")
ACTIVE_STATES = frozenset(("R", "S", "D", "T", "t", "I"))
CREDENTIALS = struct.Struct("3i")
MAX_CONTROLS = 16384


def json_bytes(value):
    return (json.dumps(value, sort_keys=True, indent=2, allow_nan=False) + "\n").encode()


def file_hash(path):
    digest = sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def load_runtime(manifest):
    raw = manifest.read_bytes()
    config = json.loads(raw)

    def artifact(row):
        path = (manifest.parent / row["path"]).resolve(strict=True)
        pin = row["sha256"]
        if not path.is_file() or not re.fullmatch("[0-9a-f]{64}", pin) or file_hash(path) != pin:
            raise ValueError(f"Runtime digest mismatch for {path.name}")
        return path

    cli, core, parser = (artifact(config[name]) for name in ("binary", "core", "parser"))
    libraries = [artifact(row) for row in config.get("libraries", [])]
    argv = [str(cli)]
    if "loader" in config:
        loader = artifact(config["loader"])
        supplied = config.get("library_directories")
        directories = (list(dict.fromkeys(path.parent for path in (core, parser, *libraries)))
                       if supplied is None else [(manifest.parent / item).resolve(strict=True) for item in supplied])
        if not directories or any(not path.is_dir() or ":" in str(path) for path in directories):
            raise ValueError("Supply valid portable library directories")
        inhibit = ":".join(["", str(cli), *[part for lib in (core, parser, *libraries)
                                           for part in (lib.name, str(lib))]])
        argv = [str(loader), "--inhibit-cache", "--inhibit-rpath", inhibit, "--library-path",
                ":".join(map(str, directories)), *argv]
    return argv, {str(cli), str(core), str(parser)}, config["core"]["sha256"], sha256(raw).hexdigest()


def runtime_command(manifest: Path):
    """Return verified caller-built cvc5 argv and required live mapped paths."""
    argv, required_maps, _, _ = load_runtime(manifest.resolve(strict=True))
    return argv, required_maps


def physical_cpus(text):
    allowed = os.sched_getaffinity(0)
    requested = list(map(int, text.split(","))) if text is not None else sorted(allowed)
    if len(set(requested)) != len(requested) or not set(requested) <= allowed:
        raise ValueError("CPU IDs must be distinct and inside this process's allowed affinity")
    lanes = {}
    for cpu in requested:
        cpu_path = Path("/sys/devices/system/cpu") / f"cpu{cpu}"
        topology = cpu_path / "topology"
        key = tuple((topology / name).read_text().strip() for name in ("physical_package_id", "core_id"))
        packages = sorted(node.name for node in cpu_path.glob("node[0-9]*"))
        if len(packages) != 1:
            raise ValueError(f"CPU {cpu} has no unique NUMA node")
        lane = lanes.setdefault(packages[0], {})
        lane.setdefault(key, cpu)
    if text is not None and (len(requested) != 16 or len(lanes) != 1):
        raise ValueError("Supply exactly 16 physical CPUs on one NUMA node")
    for lane in lanes.values():
        if len(lane) >= 16:
            return list(lane.values())[:16]
    raise ValueError("The cvc5 profile needs 16 allowed physical cores on one NUMA node")


def executable_maps(pid):
    try:
        with open(f"/proc/{pid}/maps", encoding="utf-8") as stream:
            return {line.split(maxsplit=5)[-1].rstrip("\n") for line in stream if "/" in line}
    except FileNotFoundError:
        return set()


def exited_unreaped(pid):
    return os.waitid(os.P_PID, pid, os.WEXITED | os.WNOWAIT | os.WNOHANG) is not None


def stop_group(pid):
    try:
        os.killpg(pid, signal.SIGKILL)
    except ProcessLookupError:
        return


def drain_control(receiver, credentials, start, records):
    for _ in range(64):
        try:
            data, ancillary, flags, _ = receiver.recvmsg(2048, socket.CMSG_SPACE(CREDENTIALS.size))
        except BlockingIOError:
            return False
        messages = [raw for level, typ, raw in ancillary
                    if level == socket.SOL_SOCKET and typ == socket.SCM_CREDENTIALS]
        if (flags & (socket.MSG_TRUNC | socket.MSG_CTRUNC) or len(messages) != 1
                or len(messages[0]) != CREDENTIALS.size or CREDENTIALS.unpack(messages[0]) != credentials):
            raise ValueError("Unowned or incomplete native control datagram")
        packet = json.loads(data)
        received = time.monotonic_ns()
        if (not isinstance(packet, dict) or packet.get("pid") != credentials[0]
                or packet.get("query_start_ns") != start or packet.get("tid", credentials[0]) != credentials[0]):
            raise ValueError("Control datagram does not belong to the original solver")
        valid = (valid_terminal_control(packet, credentials[0], start, received)
                 if packet.get("event") == TERMINAL else _valid_control(packet))
        stamp = packet.get("observed_ns", packet.get("watermark_ns"))
        if not valid or type(stamp) is not int or not start <= stamp <= received or len(records) >= MAX_CONTROLS:
            raise ValueError("Malformed or unbounded native control evidence")
        records.append({"packet": packet, "received_ns": received})
    return True


def phase_view(tap, horizon, labels):
    view = tap.coverage_input(horizon, policy=labels[0] if len(labels) == 1 else None)
    due = tap.clock["query_start_ns"] + horizon * SECOND
    view["acknowledgments"] = {}
    for index, item in tap._records.items():
        if (item.frame["observed_ns"] <= due
                and all(item.evaluated_ns.get(label, due + 1) <= due for label in labels)):
            view["acknowledgments"][index] = {
                "packet_sha256": packet_identity(item.frame),
                "evaluated_ns": max(item.evaluated_ns[label] for label in labels),
            }
    return view


def direct_route(controls):
    routes = [row["packet"] for row in controls if row["packet"].get("event") == "driver_direct_qfbv"]
    return (len(routes) == 1 and routes[0].get("native_portfolio_worker_N") == 0
            and all(routes[0].get(flag) is True for flag in ROUTE_FLAGS))


def publish_nomination(output, tap, root, clock, admit):
    claim = tap.nominations.get(REPEAT)
    if claim is None or tap.capture is None or tap.root != root:
        return False
    start = clock["query_start_ns"]
    expires = start + 240 * SECOND
    observed = claim["observed_open_ns"]
    now = time.monotonic_ns()
    if not observed <= now <= expires or not admit(root, now):
        return False
    value = {
        "schema": "steersmt_bv_nomination_v1", "logic": "QF_BV", "state": "SELECTED",
        "policy": REPEAT, "horizon_s": 240, "at_ns": observed - start,
        "observed_open_elapsed_ns": observed - start, "publication_started_elapsed_ns": now - start,
        "expires_monotonic_ns": expires,
        "remaining_budget_ns": claim["remaining_ns"], "root": root, "clock": clock,
        "provider_calls": 0, "solver_actions": 0,
    }
    # Consumers only see a fully written event, even if they poll it while cvc5 is running.
    with NamedTemporaryFile(dir=output, delete=False) as temp:
        staging = Path(temp.name)
        try:
            temp.write(json_bytes(value))
            temp.flush()
            os.fsync(temp.fileno())
            scan_requested = time.monotonic_ns()
            if scan_requested > expires:
                return False
            tap.capture.scan(force=True)
            witness = tap.open_witness(scan_requested)
            final_check = time.monotonic_ns()
            if (witness is None or final_check > expires or not admit(root, final_check)
                    or time.monotonic_ns() > expires):
                return False
            # Linking is atomic, but consumers should check the expiry at receipt.
            os.link(staging, output / "nomination.json")
        finally:
            staging.unlink()
    return True


def run_original(runtime, query, output, cpus):
    argv, required_maps, core_sha, manifest_sha = runtime
    command = [*argv, *FLAGS, str(query)]
    launch = {"runtime_manifest_sha256": manifest_sha, "input_sha256": file_hash(query),
              "argv": command, "CPU_ids": cpus, "budget_s": 600}
    launch_bytes = json_bytes(launch)
    (output / "profile.json").write_bytes(launch_bytes)
    controls, control_error, phase_error = [], None, None
    root, mapped = None, False
    clock = query_clock(600)
    start, deadline = clock["query_start_ns"], clock["query_deadline_ns"]

    def read_owned(pid):
        if root is None or pid != root["pid"]:
            return None
        current = owned_process(pid)
        if (current is not None and current["state"] in ACTIVE_STATES
                and all(current[key] == value for key, value in root.items())):
            return current
        return None

    def admit(candidate, when):
        return mapped and candidate == root and start <= when <= time.monotonic_ns() and read_owned(root["pid"]) is not None

    def child_limits():
        os.sched_setaffinity(0, cpus)
        resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
        resource.setrlimit(resource.RLIMIT_AS, (32 * 1024**3, 32 * 1024**3))

    tap = OwnedPhaseAckTap(admit_owned_root=admit)
    tap.read_owned = read_owned
    control_in, control_out = channel()
    job = {"query_clock": clock, "job_id": f"bv-{start}", "host_profile_sha256": sha256(launch_bytes).hexdigest()}
    env = tap.env({
        "PATH": os.defpath, "LANG": "C", "LC_ALL": "C", "CVC5_LLM_ENABLE": "0",
        "CVC5_STEER_TIMEOUT_PREDICTION_PROBE": "0",
        "CVC5_STEER_EAGER_PHASE_COVERAGE": "1",
        "CVC5_STEER_EAGER_PHASE_COVERAGE_FD": str(control_out.fileno()),
        "CVC5_STEER_EAGER_PHASE_COVERAGE_QUERY_START_NS": str(start),
    })
    tap.init(SimpleNamespace(job=job))
    watchdog = False
    published = False
    flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_APPEND | os.O_CLOEXEC
    try:
        with os.fdopen(os.open(output / "stdout.txt", flags, 0o600), "wb") as out, \
                (output / "stderr.txt").open("xb") as err, selectors.DefaultSelector() as selector:
            selector.register(control_in, selectors.EVENT_READ)
            selector.register(tap.receiver, selectors.EVENT_READ)
            with subprocess.Popen(
                command, env=env, stdout=out, stderr=err, stdin=subprocess.DEVNULL,
                pass_fds=tap.pass_fds((control_out.fileno(),)), preexec_fn=child_limits,
                start_new_session=True,
            ) as child:
                capture = None
                try:
                    control_out.close()
                    tap.sender.close()
                    first = owned_process(child.pid)
                    if first is None:
                        raise RuntimeError("Could not bind the original process birth")
                    root = {key: first[key] for key in UID_FIELDS}
                    capture = StdoutCapture(job, output, child.pid, out.fileno(), clock, reader=owned_process)
                    supervisor = SimpleNamespace(job=job, stdout_capture=capture, directory=output)
                    credentials = (child.pid, root["uid"], os.getgid())
                    while not exited_unreaped(child.pid):
                        if not mapped:
                            mapped = required_maps <= executable_maps(child.pid)
                        capture.scan()
                        if control_error is None:
                            try:
                                drain_control(control_in, credentials, start, controls)
                            except (ValueError, TypeError, OSError) as error:
                                control_error = str(error)
                                selector.unregister(control_in)
                        if mapped and phase_error is None and read_owned(child.pid) is not None:
                            try:
                                tap.drain(supervisor, {child.pid: root})
                            except (ValueError, TypeError, OSError) as error:
                                phase_error = str(error)
                                selector.unregister(tap.receiver)
                            if (not published and phase_error is None and control_error is None
                                    and tap.nominations.get(REPEAT) and direct_route(controls)):
                                published = publish_nomination(output, tap, root, clock, admit)
                        if time.monotonic_ns() >= deadline + 12 * SECOND:
                            watchdog = not exited_unreaped(child.pid)
                            if watchdog:
                                stop_group(child.pid)
                            break
                        if mapped:
                            selector.select(0.015)
                        else:
                            time.sleep(0.005)
                    if control_error is None and not watchdog:
                        try:
                            while drain_control(control_in, credentials, start, controls):
                                pass
                        except (ValueError, TypeError, OSError) as error:
                            control_error = str(error)
                    captured = capture.finish()
                    capture = None
                    exit_code = child.wait(timeout=3)
                    policy = None
                    if phase_error is None and control_error is None:
                        try:
                            policy = tap.finish(supervisor)
                        except (ValueError, TypeError, OSError) as error:
                            phase_error = str(error)
                finally:
                    if child.poll() is None:
                        stop_group(child.pid)
                        child.wait(timeout=3)
                    if capture is not None:
                        capture.finish()
    finally:
        control_in.close()
        control_out.close()
        tap.close()

    scope = {
        "clock": {"query_start_ns": start, "query_deadline_ns": deadline}, "root_handle": root,
        "launch_sha256": job["host_profile_sha256"], "build_sha256": core_sha,
        "input_sha256": launch["input_sha256"],
    }
    # Stdout is bound to the launched PID birth and was finalized before reaping it.
    root_verified = mapped and root == captured["root_handle"]
    phase_root_verified = root_verified and root == tap.root and not tap.root_identity_conflict
    authority = {
        "scope_sha256": scope_sha256(scope), "launch_root_verified": root_verified,
        "continuous_original_ownership_verified": root_verified,
        "sole_eligible_producer_inventory_verified": phase_root_verified and direct_route(controls),
        "owned_channels_verified": phase_root_verified and control_error is None and phase_error is None,
    }
    phases, elapsed = {}, {}
    if authority["owned_channels_verified"] and authority["sole_eligible_producer_inventory_verified"]:
        phases = {f"{h}:{'|'.join(labels)}": phase_view(tap, h, labels) for h in HORIZONS for labels in RULE_GROUPS}
        elapsed = {h: datum["private_root_witness"] for h, datum in tap.elapsed_witness.items()}
    analysis = analyze_linked_run(scope, captured, exit_code, phases, controls, authority=authority,
                                  cutoff_witnesses=elapsed, policy=policy)
    return {
        "analysis": analysis, "scope": scope, "authority": authority, "native_exit_code": exit_code,
        "watchdog_signalled": watchdog, "control_error": control_error, "phase_error": phase_error,
        "received_controls_N": len(controls),
        "live_nomination_published": published, "provider_calls": 0, "solver_actions": 0,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime-manifest", type=Path, required=True)
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cpus", metavar="CPU,CPU,…")
    options = parser.parse_args()
    runtime = load_runtime(options.runtime_manifest.resolve(strict=True))
    cpus = physical_cpus(options.cpus)
    source = options.input.resolve(strict=True)
    if not source.is_file():
        raise ValueError("Input must be a regular file containing one SMT2 query")
    output = options.output.resolve()
    output.mkdir(mode=0o700)
    query = output / "input.smt2"
    query.write_bytes(source.read_bytes())
    report = run_original(runtime, query, output, cpus)
    (output / "report.json").write_bytes(json_bytes(report))
    print(json.dumps(report, sort_keys=True, allow_nan=False))
