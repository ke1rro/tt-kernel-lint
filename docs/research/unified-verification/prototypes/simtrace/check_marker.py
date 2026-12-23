#!/usr/bin/env python3
"""Check pc attribution against explicit markers in the kernel.

usage: check_marker.py       runs one configuration on the WH and BH simulators
A copy of reconfig_fixed.cpp stores __LINE__ to the marker address of its thread before
each call in kernel_main. The simulator puts the last marker into every record it
causes. The line of the kernel_main frame, found from the pc alone, must be the same."""

import collections
import pathlib
import re
import subprocess
import sys

from attribute import attribute

HERE = pathlib.Path(__file__).resolve().parent
ENV = pathlib.Path("/home/user/ttkl-env")
OUT = ENV / "runs/marker"
SOURCE = HERE.parent / "corpus/reconfig_repro/kernels/reconfig_fixed.cpp"
ADDRESS = {"wh": 15120, "bh": 15312}
STATEMENT = re.compile(r"^(\s+)(?!return|for|if)(\w[\w.]*(?:<.*>)?\(.*\);)$")


def marked_kernel(arch):
    """Write the marked copy and return its path and the number of marked calls."""
    define = (
        "#define MARK() (*reinterpret_cast<volatile uint32_t*>"
        f"({ADDRESS[arch]} + 4 * COMPILE_FOR_TRISC) = __LINE__)"
    )
    lines, count = SOURCE.read_text().splitlines(), 0
    start = next(i for i, line in enumerate(lines) if "void kernel_main" in line)
    for index in range(start, len(lines)):
        lines[index], changed = STATEMENT.subn(r"\1MARK(); \2", lines[index])
        count += changed
    lines.insert(start, define)
    path = OUT / arch / "reconfig_marked.cpp"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("\n".join(lines) + "\n")
    return path, count


def check(arch):
    kernel, count = marked_kernel(arch)
    name = f"{arch}-marked"
    subprocess.run(
        [
            "python3",
            str(HERE.parent / "corpus/run.py"),
            name,
            arch,
            "--trace",
            "--out",
            str(OUT),
            "--",
            str(ENV / "bin/reconfig_repro_v2"),
            str(kernel.parent),
            kernel.name,
            "2",
            "0",
        ],
        check=True,
    )
    result = collections.Counter()
    for record, _, stack in attribute(
        str(OUT / f"{name}.trace"), str(OUT / f"{name}.cache")
    ):
        if record["kind"] in ("CTX", "MRK", "KRN"):
            continue
        line = next(
            (line for name, file, line in stack if file.endswith(kernel.name)), None
        )
        if not record["region"]:
            result["before the first marker"] += 1
        elif line is None:
            result["no kernel_main frame"] += 1
        else:
            result["same line" if line == record["region"] else "DIFFERENT LINE"] += 1
    print(arch, f"{count} marked calls", dict(result))
    return result["DIFFERENT LINE"] == 0 and result["same line"] > 0


if __name__ == "__main__":
    sys.exit(0 if all([check(arch) for arch in ADDRESS]) else 1)
