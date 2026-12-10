# QF_BV timeout observer

The observer runs one user-supplied SMT2 query with a 600-second native cvc5 budget and a 16-physical-core affinity on one NUMA node. It records the Repeat25 decision and the continuous Half comparison at 240 and 360 seconds. The solver retains control of the search and the SAT or UNSAT verdict.

Run from the release directory on Linux with Python 3.8 or newer. The cvc5 build must provide the eager CaDiCaL phase stream and the matching route, producer watermark and terminal control packets.

```sh
python -m bv --runtime-manifest runtime.json --input case.smt2 --output run-bv
python -m bv.check_observer
```

The runner chooses 16 physical cores from the allowed affinity. Use `--cpus` with 16 comma-separated Linux CPU IDs to supply an explicit mask. Each ID must represent a different physical core on the same NUMA node. The output directory must be new.

Use the caller-built runtime manifest format below. Each digest is a lowercase SHA-256 of the named file. Relative paths resolve from the manifest. The optional `loader` uses the shared library directories derived from `core`, `parser` and `libraries`. An optional `library_directories` array overrides their order for a portable runtime. Without `loader`, the system dynamic loader must map the three pinned runtime files.

```json
{
  "binary": {"path": "bin/cvc5", "sha256": "<64 hex digits>"},
  "core": {"path": "lib/libcvc5.so.1", "sha256": "<64 hex digits>"},
  "parser": {"path": "lib/libcvc5parser.so.1", "sha256": "<64 hex digits>"},
  "loader": {"path": "loader/ld-linux-x86-64.so.2", "sha256": "<64 hex digits>"},
  "libraries": []
}
```

## Online signal

`nomination.json` is published atomically when Repeat25 has a verified same-root positive by 240 seconds and the original is still live. Its `observed_open_elapsed_ns` is the monotonic elapsed time of the owned stdout witness. The file reports an observation that a caller can monitor. The runner only records evidence and does not dispatch a model call. It also writes the exact input copy, launch profile, stdout journal and final `report.json` to the run directory.

Repeat25 compares two accepted native windows in the same process birth, producer context, origin and structure generation. Each window must pass the native maturity and depth guards and have recent conflicts below 75% of its reference conflict count. The windows must be separated by 20 to 60 seconds. The second accepted window is followed by a fresh, complete scan of the original's append-only stdout with a post-scan root identity check.

Typed producer watermarks and acknowledgments establish whether the reporting horizon had complete observer coverage. A missing runtime map, wrong route, unattested cutoff, or incomplete producer and receiver record leaves the corresponding evidence unknown. An independently verified early native verdict can establish that the query closed before entry to the observer. The nominal cutoff time, actual scan time and final result have separate fields.

## Integration

- `bv.runner.runtime_command(manifest)` verifies the runtime manifest and returns absolute command arguments and the required live mapped paths.
- `bv.observer.OwnedPhaseAckTap` wraps the original Half and Repeat25 implementations behind a Linux credentialled datagram channel. Its caller supplies the exact live-root verifier and the owned stdout capture.
- `bv.stdout_capture.StdoutCapture` binds append-only stdout to the original PID, process birth, UID and clock.
- `bv.linked_terminal_analyzer.analyze_linked_run` combines the owned terminal record with the acknowledged phase prefix. `native_prefix_core.py`, `cutoff_reducer.py` and `terminal_prefix.py` handle that producer chain.

`observer.py`, `stdout_capture.py` and `native_prefix_core.py` retain the tested source bodies. The three reducer modules use package-relative imports. The launcher adapts the original collection path to work with user-supplied files and local CPU affinity.
