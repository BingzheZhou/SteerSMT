"""Generate a path-and-SHA-256 manifest for an existing cvc5 runtime."""

import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
from tempfile import NamedTemporaryFile


def artifact(path, base):
    source = path.resolve(strict=True)
    if not source.is_file():
        raise ValueError(f"Expected a regular runtime file: {path}")
    digest = sha256()
    with source.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    if base is not None:
        try:
            source = source.relative_to(base)
        except ValueError:
            pass
    return {"path": str(source), "sha256": digest.hexdigest()}


def write_new(path, text):
    # A hard link publishes the full manifest without replacing an existing path.
    with NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent, delete=False) as output:
        temporary = Path(output.name)
        try:
            output.write(text)
            output.flush()
            os.link(temporary, path)
        finally:
            temporary.unlink()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("binary", "core", "parser"):
        parser.add_argument(f"--{name}", type=Path, required=True)
    parser.add_argument("--loader", type=Path)
    parser.add_argument("--library", type=Path, action="append", default=[], help="additional library, repeatable")
    parser.add_argument("--output", type=Path, help="new JSON file, or omit for stdout with absolute paths")
    options = parser.parse_args()
    try:
        base = options.output.parent.resolve(strict=True) if options.output is not None else None
        manifest = {key: artifact(getattr(options, key), base) for key in ("binary", "core", "parser")}
        if options.loader is not None:
            manifest["loader"] = artifact(options.loader, base)
        if options.library:
            manifest["libraries"] = [artifact(path, base) for path in options.library]
        text = json.dumps(manifest, indent=2, sort_keys=True) + "\n"
        if options.output is None:
            print(text, end="")
        else:
            write_new(base / options.output.name, text)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
