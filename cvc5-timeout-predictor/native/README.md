# Native cvc5 observation sources

The tested runtimes trace back to cvc5 commit `6f2bc560651b6b739de93519f5cc815c182a0027` and CaDiCaL tag `rel-2.1.3-elevate`. The recorded toolchain used GNU 13.3 for the cvc5 objects and Clang 20 for the patched CaDiCaL archive. The arithmetic and BV stacks have distinct solver libraries and telemetry hooks.

[source_snapshot_v1](source_snapshot_v1/) contains the retained source, third-party notices, and separate include views for the changed translation units. [source_lock.json](source_lock.json) records exact source hashes, translation-unit precedence, and the CLI and core identities of the measured runtimes. Preserve this precedence when applying the retained source to the matching build tree. A fresh build also requires regenerating the build and dependency configuration and validating the mixed-toolchain link.

Verify the checked-out source snapshot from the predictor directory.

```sh
python3 -B native/materialize.py \
  --lock-sha256 83a4a2d56c33f406443e74ed8a18eae2f07b0a5f613c79dda6a78bd4072cb0b0 \
  --verify native/source_snapshot_v1
```

Nine generated BV headers were captured from retained sources and lack an independent prior build-time digest. A generated header preserves the original generator-command comments. This release verifies the published source hashes and exercises the predictors with existing instrumented runtimes. Fresh binary reproducibility remains unverified. See [third-party notices](THIRD_PARTY.md) for the included dependency headers.
