# Public SMT-LIB inputs

[`public-2273.tsv`](public-2273.tsv) lists the 2,273 exact input files for the four-logic cvc5 cohort. Its columns give the logic, source family, relative file path, SHA-256, and byte count. The manifest contains 622 QF_BV, 689 QF_LIA, 294 QF_LRA, and 668 QF_NIA inputs, totaling 634,786,801 bytes before compression. The manifest SHA-256 is `9717fc2dc3b9c71dbd8c03e55f7a60029c4efb404cda4a98058c36ed42f0f144`.

## Verify released inputs

Use Python 3.9 or later. If you have the four `QF_BV.tar.zst`, `QF_LIA.tar.zst`, `QF_LRA.tar.zst`, and `QF_NIA.tar.zst` files from GitHub, place them in this directory. From this directory, extract them into one fresh root with `tar` and Zstandard support.

```sh
mkdir extracted
for logic in QF_BV QF_LIA QF_LRA QF_NIA
do
  tar --zstd -xf "$logic.tar.zst" -C extracted || exit 1
done
python3 collect_public_2273.py extracted
```

You can also run the collector against your own extracted non-incremental SMT-LIB corpus. Pass the directory containing `QF_LIA/`, `QF_LRA/`, `QF_NIA/`, and `QF_BV/` or their numeric-suffix variants, such as `QF_LIA-13226/`. The collector checks every file's byte count and SHA-256. The default is read-only. Add `--output selected` to copy the verified files into a fresh directory using the manifest's canonical paths. The destination appears only after every input verifies.

```sh
python3 collect_public_2273.py /path/to/non-incremental --output selected
```

The SMT-LIB non-incremental archive catalog includes the 2024 and 2025 releases. Exact upstream archive provenance is incomplete for this snapshot. Use the same collector to establish which extracted files match. [SMT-LIB 2024](https://zenodo.org/records/11061097) · [SMT-LIB 2025](https://zenodo.org/records/16740866)

The AriParti artifact also contains arithmetic inputs under `AriParti-AE/benchmarks/QF_LIA-13226/`, `QF_LRA-1753/`, and `QF_NIA-25358/`. The collector still needs QF_BV from another source to verify the entire cohort. [AriParti artifact](https://zenodo.org/records/10948392)

## Attribution

The benchmark inputs come from the SMT-LIB non-incremental benchmark library and are distributed under [Creative Commons Attribution 4.0 International](https://creativecommons.org/licenses/by/4.0/). Names and source-family paths identify the original benchmarks. Original file bytes, including author, source, attribution, and license fields where present, are preserved. The archives select and compress a subset of the benchmark library. See the [SMT-LIB release notice](https://groups.google.com/g/smt-lib/c/H4NMdnjXj6I) and [SMT-LIB catalog license handling](https://github.com/SMT-LIB/SMT-LIB-db/blob/main/modules/benchmarks.py#L152-L162).
