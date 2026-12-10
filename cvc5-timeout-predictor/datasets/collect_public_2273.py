"""Verify or collect the frozen public SMT-LIB inputs from an extracted corpus."""

import argparse
from collections import Counter
from contextlib import nullcontext
import csv
from hashlib import sha256
from io import StringIO
import os
from pathlib import Path, PurePosixPath
import re
import sys
from tempfile import TemporaryDirectory


MANIFEST = Path(__file__).with_name("public-2273.tsv")
MANIFEST_SHA256 = "9717fc2dc3b9c71dbd8c03e55f7a60029c4efb404cda4a98058c36ed42f0f144"
FIELDS = ["logic", "family", "path", "sha256", "bytes"]
COUNTS = {"QF_BV": 622, "QF_LIA": 689, "QF_LRA": 294, "QF_NIA": 668}
TOTAL_BYTES = 634_786_801


def read_manifest():
    raw = MANIFEST.read_bytes()
    if sha256(raw).hexdigest() != MANIFEST_SHA256:
        raise ValueError("Manifest SHA-256 does not match the frozen public roster")
    reader = csv.DictReader(StringIO(raw.decode("utf-8")), delimiter="\t")
    if reader.fieldnames != FIELDS:
        raise ValueError("Unexpected manifest columns")
    rows = []
    for row in reader:
        path = PurePosixPath(row["path"])
        if (len(path.parts) < 3 or path.parts[:2] != (row["logic"], row["family"])
                or path.as_posix() != row["path"] or ".." in path.parts or "\\" in row["path"]
                or path.suffix != ".smt2" or re.fullmatch("[0-9a-f]{64}", row["sha256"]) is None):
            raise ValueError(f"Invalid manifest entry on line {reader.line_num}")
        size = int(row["bytes"])
        if size <= 0:
            raise ValueError(f"Invalid byte count on line {reader.line_num}")
        rows.append((path, row["sha256"], size))
    if (Counter(path.parts[0] for path, _, _ in rows) != COUNTS
            or len({path for path, _, _ in rows}) != len(rows)
            or len({digest for _, digest, _ in rows}) != len(rows)
            or sum(size for _, _, size in rows) != TOTAL_BYTES):
        raise ValueError("Manifest identities, totals or per-logic counts differ from the frozen roster")
    return rows


def candidate_directories(root, logic):
    names = [root / logic]
    names.extend(path for path in sorted(root.glob(f"{logic}-*"))
                 if re.fullmatch(f"{logic}-[0-9]+", path.name))
    return [path for path in names if path.is_dir()]


def check_input(source, root, expected_sha, expected_bytes, destination):
    path = source.resolve(strict=True)
    if not path.is_relative_to(root) or not path.is_file():
        raise ValueError("input is not a regular file inside the dataset root")
    if path.stat().st_size != expected_bytes:
        raise ValueError(f"expected {expected_bytes} bytes")
    digest = sha256()
    size = 0
    if destination is not None:
        destination.parent.mkdir(parents=True, exist_ok=True)
    output_context = destination.open("wb") if destination is not None else nullcontext()
    with output_context as output, path.open("rb") as handle:
        for block in iter(lambda: handle.read(1024 * 1024), b""):
            size += len(block)
            if size > expected_bytes:
                raise ValueError(f"input grew beyond {expected_bytes} bytes")
            digest.update(block)
            if output is not None:
                output.write(block)
    if size != expected_bytes or digest.hexdigest() != expected_sha:
        raise ValueError(f"expected {expected_bytes} bytes and SHA-256 {expected_sha}")


def verify(root, rows, collected=None):
    directories = {logic: candidate_directories(root, logic) for logic in COUNTS}
    for relative, digest, size in rows:
        logic, *parts = relative.parts
        if not directories[logic]:
            raise ValueError(f"No {logic}/ or {logic}-<count>/ directory under {root}")
        destination = collected.joinpath(*relative.parts) if collected is not None else None
        errors = []
        for directory in directories[logic]:
            candidate = directory.joinpath(*parts)
            try:
                check_input(candidate, root, digest, size, destination)
            except FileNotFoundError:
                errors.append(f"{directory.name}: missing")
            except (OSError, ValueError) as exc:
                errors.append(f"{directory.name}: {exc}")
            else:
                break
        else:
            raise ValueError(f"{relative}: no exact input found ({', '.join(errors)})")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path, help="extracted non-incremental SMT-LIB dataset root")
    parser.add_argument("--output", type=Path, help="new directory to receive the verified inputs")
    args = parser.parse_args()
    try:
        root = args.root.resolve(strict=True)
        if not root.is_dir():
            raise ValueError(f"Dataset root is not a directory: {root}")
        rows = read_manifest()
        if args.output is None:
            verify(root, rows)
        else:
            output = args.output.absolute()
            if os.path.lexists(output):
                raise ValueError(f"Output already exists: {output}")
            with TemporaryDirectory(prefix=".collect-public-2273-", dir=output.parent) as temp:
                collected = Path(temp) / "inputs"
                collected.mkdir()
                verify(root, rows, collected)
                if os.path.lexists(output):
                    raise ValueError(f"Output already exists: {output}")
                collected.rename(output)
    except (OSError, RuntimeError, ValueError) as exc:
        print(f"Verification failed: {exc}", file=sys.stderr)
        return 1
    summary = ", ".join(f"{logic} {count}" for logic, count in COUNTS.items())
    print(f"Verified {len(rows)} inputs and {TOTAL_BYTES:,} bytes ({summary}).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
