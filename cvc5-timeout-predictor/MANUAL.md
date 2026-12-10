# SteerSMT online timeout predictor for cvc5

This source package predicts whether a 16-core cvc5 query will reach its **600-second** timeout. The predictor observes the running query and can emit one nomination by **240 seconds**. The native solver keeps running to provide the comparison label. The observer makes zero model calls.

## Online signals and cutoff

The arithmetic policies use native conflicts, decisions, trail size, worker coverage, and conflict and decision rates over 5 and 20 CPU-second windows. The frozen family-specific scores also use the actual query age and missingness indicators. They encode conflict-rate changes in either direction. Calibrate the decision thresholds on the intended solver, configuration, and benchmark population when adapting this policy.

| Logic | Rule |
| --- | --- |
| QF_LIA | Take the first valid native snapshot in each of the 120–200 s and 200–215 s windows. Require two sufficiently separated high scores. Use threshold 0.35 for nec-smt. For Bromberger, nominate at the earlier of a confirmed 0.25 score and a successful same-query open check between 239 and 240 s. |
| QF_LRA | Score the 120 s and 200 s windows at 0.45 and recheck the same open query 30 s after score confirmation. |
| QF_NIA | Score the 30, 60, 120 and 200 s windows at 0.45 and recheck the same open query 30 s after score confirmation. |
| QF_BV | In the direct eager SAT phase, require two qualifying conflict-rate drops in the same worker generation, 20–60 s apart. Each short-window rate must be below 0.75 of the reference rate. Verify that the same original query remains open. |

The successful recheck time is measured on the actual query clock. A missing required observation can yield `UNKNOWN`. Evidence of a natural solve before the earliest possible nomination yields `NOT_SELECTED`.

## Run locally

Use Linux, Python 3.9 or newer, and a cvc5 runtime with the matching native observation hooks. For the native sources and build provenance, see [native/README.md](native/README.md). The archived arithmetic runtime uses a pinned 53-file ELF closure. A local instrumented build can use the path-and-SHA-256 format documented in [bv/README.md](bv/README.md).

Use the manifest generator to pin an existing instrumented runtime. The optional `--loader` and repeatable `--library` flags support a bundled dynamic loader and libraries. The generator records file paths and hashes. The runner checks that the pinned CLI, core library and parser library are mapped when it starts.

```sh
python3 make_runtime_manifest.py --binary bin/cvc5 --core lib/libcvc5.so.1 \
  --parser lib/libcvc5parser.so.1 --output runtime-arithmetic.json
```

Generate a separate manifest for the matching BV build. Run one single-query SMT-LIB file per command, with an unused output directory and 16 physical cores on one NUMA node.

```sh
python3 -m arithmetic --runtime-manifest runtime-arithmetic.json \
  --logic QF_NIA --family AProVE --input case-nia.smt2 --output run-nia
python3 -m bv --runtime-manifest runtime-bv.json \
  --input case-bv.smt2 --output run-bv
```

For an extracted original arithmetic archive, pass `--runtime-bundle DIRECTORY` in place of the arithmetic manifest. The supported arithmetic family names are:

- QF_LIA: `20180326-Bromberger` and `nec-smt`
- QF_LRA: `LassoRanker` and `meti-tarski`
- QF_NIA: `AProVE` and `20220315-MathProblems`

Supply the correct family before the run. The [benchmark cohort](datasets/) gives the exact input paths and content hashes for QF_LIA, QF_LRA, QF_NIA, and QF_BV. Monitor `nomination.json` for `state: SELECTED`. Its `at_ns` records the authenticated decision time relative to query start. A consumer can use `expires_monotonic_ns` on the same host and recheck the original query before acting. At closure arithmetic writes `prediction.json` and QF_BV writes `report.json`. Both retain evidence for unknown states.

```sh
python3 -m unittest discover -s tests -v
python3 -m bv.check_observer
```

## Evaluate new runs

To compute the confusion counts for completed local runs, pass their output directories to the evaluator. It keeps unknown native outcomes and incomplete nomination evidence as distinct states. The `notification_files_N` field counts notification files present in the completed runs.

```sh
python3 evaluate_runs.py run-nia run-bv
```

Count a timely nomination on a confirmed native timeout as a true positive. Count a nomination on a query that cvc5 would solve within the budget as a false alert. Report timeout recall, false alerts among native solves, and time from query start to nomination. Keep unverified native outcomes and missing observations visible when computing the metrics.
