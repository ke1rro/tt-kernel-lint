#!/usr/bin/env python3
"""Compare the rule for copies in the math thread with the device code.

usage: copy_formats.py --executable PATH [--jobs N] [--out OUT.json]
                       [--metal DIR] [--sfpi DIR]

Every kernel initializes a copy for one format and copies a tile of another one. All
pairs of formats run with each entry of COPIES, on both architectures and with both
widths of the destination register.

The oracle compiles the kernel with SFPI GCC and runs it in the interpreter of
device_code.py. The kernel is right if the copy issues the same instructions with the
same configuration as after a second, matching init. On Blackhole, a floating-point
datum with an exponent of eight bits may also be moved into a 32-bit register instead of
being added to zero. This even keeps the sign of -0.0 (evidence/copy-zero-sign.json). A
move does not widen an exponent of five bits (MOVA2D.md).

32-bit formats are left out, because the unpack thread writes them to the destination
register. Int8 with a 16-bit register is left out, because no init makes it work
(evidence/integers-in-narrow-destination.json). The configured formats always fit the
tile. source_formats.py checks what happens otherwise.

The exit status is 1 if an answer is wrong, 2 for a usage error, and 0 otherwise.
"""

import argparse
import collections
import concurrent.futures
import functools
import itertools
import json
import sys
import tempfile
from pathlib import Path

import device_code
import fuzz
import oracle
from source_formats import NAMES, TILE_SIZES, is_short

INT8, UINT16, INT32 = 14, 9, 8
FORMATS = [number for number in NAMES if number != INT32]
MOVABLE = [
    number for number in FORMATS if "Int" not in NAMES[number] and not is_short(number)
]
DATACOPY = "llk_math_eltwise_unary_datacopy_init<DataCopyType::A2D, DST_ACCUM_MODE"
COPIES = {
    "copy": ("copy_init({});", "copy_tile(0, 0, 0);"),
    "copy, init for the other width": (
        "copy_init<!DST_ACCUM_MODE>({});",
        "copy_tile(0, 0, 0);",
    ),
    "copy, init for the integer FPU": (
        f"MATH(({DATACOPY}, BroadcastType::NONE, true>({{}})));",
        "copy_tile(0, 0, 0);",
    ),
    "transpose": ("transpose_init({});", "transpose_tile(0, 0, 0);"),
    "tilize": ("tilize_init({}, 1, 16);", "tilize_block(0, 1, 16);"),
    "untilize": ("untilize_init({});", "untilize_block(0, 1, 16);"),
}
MATCHING = {name: "copy_init({});" for name in COPIES if name.startswith("copy")}
KERNEL = """#include "api/compute/common.h"
#include "api/compute/tile_move_copy.h"
#include "api/compute/tilize.h"
#include "api/compute/transpose.h"
#include "api/compute/untilize.h"

void kernel_main() {{
    compute_kernel_hw_startup(0, 16);
    copy_init(0);
    {inits}
    tile_regs_acquire();
    {first}
    {copy}
    {last}
    tile_regs_commit();
}}
"""


def kernel(name, is_initialized_again, marks=("", "")):
    """Return the text of a kernel that copies buffer 0 after an init for buffer 2."""
    init, copy = COPIES[name]
    inits = [init.format(2)]
    if is_initialized_again:
        inits.append(MATCHING.get(name, init).format(0))
    first, last = marks
    return KERNEL.format(inits="\n    ".join(inits), copy=copy, first=first, last=last)


def use(initialized, copied):
    """Return the formats of the buffers 2 and 0."""
    pairs = (2, initialized), (0, copied)
    return {buffer: (number, TILE_SIZES.get(number, 1088)) for buffer, number in pairs}


def trace(paths, job, is_initialized_again):
    """Return what the math thread does for the copy."""
    arch, wide, name, initialized, copied = job
    metal, sfpi, work = paths
    text = kernel(name, is_initialized_again, map(device_code.mark, (1, 2)))
    formats = oracle.FORMATS | use(initialized, copied)
    with tempfile.TemporaryDirectory(dir=work) as directory:
        log = device_code.write_context(
            arch, Path(directory), text, metal, sfpi, False, formats, wide
        )
        result = device_code.run_role(arch, log, "math", sfpi, (1, 1, 1, 1))
    return list(result.segments(1, 2))


def writes_lower_half(job):
    """Whether the init selects the move for UInt16 into a 32-bit register."""
    _, wide, name, initialized, _ = job
    is_init_wide = wide != name.endswith("other width")
    return initialized == UINT16 and is_init_wide


def is_right(paths, job):
    """Whether the copy of the kernel works like one after a matching init."""
    arch, wide, _, _, copied = job
    found, wanted = (trace(paths, job, again) for again in (False, True))
    if found == wanted:
        return True
    if [state for state, _ in found] != [state for state, _ in wanted]:
        return False
    is_move_allowed = arch == "bh" and wide and copied in MOVABLE
    return is_move_allowed and not writes_lower_half(job)


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    fuzz.add_tool_arguments(parser)
    args = fuzz.parse_arguments(parser)
    jobs = [
        job
        for job in itertools.product(
            ("wh", "bh"), (False, True), COPIES, FORMATS, FORMATS
        )
        if job[1] or job[4] != INT8
    ]
    with tempfile.TemporaryDirectory() as work:
        checker = fuzz.Checker(args.executable, args.metal, args.sfpi, work)

        def answer(job):
            arch, wide, name, *formats = job
            text = kernel(name, False)
            result = checker.answer(text, f"{arch}-off", ("math",), use(*formats), wide)
            properties = result["math"].result.get("properties", {})
            return properties.get("configuration", result["math"].error)

        with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
            answers = list(pool.map(answer, jobs))
        judge = functools.partial(is_right, (checker.metal, args.sfpi, work))
        with concurrent.futures.ProcessPoolExecutor(args.jobs) as pool:
            truths = list(pool.map(judge, jobs, chunksize=4))
    records = [
        {
            "arch": arch,
            "destination": "32 bits" if wide else "16 bits",
            "copy": name,
            "initialized": NAMES[initialized],
            "copied": NAMES[copied],
            "wanted": "satisfied" if truth else "violation",
            "verdict": verdict,
        }
        for (arch, wide, name, initialized, copied), truth, verdict in zip(
            jobs, truths, answers
        )
    ]
    wrong = [record for record in records if record["verdict"] != record["wanted"]]
    counts = collections.Counter(
        (r["arch"], r["destination"], r["wanted"], r["verdict"]) for r in records
    )
    print(f"{len(records)} kernels, {len(wrong)} wrong answers")
    for (arch, destination, wanted, verdict), count in sorted(counts.items()):
        print(f"{count:6} {arch} | {destination} | {wanted} wanted | {verdict}")
    for record in wrong[:20]:
        print(*record.values(), sep=" | ")
    if args.out:
        args.out.write_text(json.dumps(records, indent=1) + "\n")
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main())
