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

A copy of any format but UInt16 into a 32-bit register also works with a cleared flag
for the sign of zero. The flag only changes how an addition reads SrcB, which holds
zeros, and they are zero only if it is cleared (MatrixUnitArithmetic.md).

32-bit formats are left out, because the unpack thread writes them to the destination
register. 8-bit integers never work with a 16-bit register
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
from source_formats import NAMES, buffer_of, is_short

INT8, UINT8, UINT16, INT32 = 14, 30, 9, 8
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
CLEARED_FLAG = "MATH((_configure_src_zero_flag_(false)));"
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


def kernel(name, additions=(), marks=("", "")):
    """Return the text of a kernel that copies buffer 0 after an init for buffer 2."""
    init, copy = COPIES[name]
    inits = [init.format(2), *additions]
    first, last = marks
    return KERNEL.format(inits="\n    ".join(inits), copy=copy, first=first, last=last)


def use(initialized, copied):
    """Return the formats of the buffers 2 and 0."""
    pairs = (2, initialized), (0, copied)
    return {buffer: buffer_of(number) for buffer, number in pairs}


def trace(paths, job, additions):
    """Return what the math thread does for the copy."""
    arch, wide, name, initialized, copied = job
    metal, sfpi, work = paths
    text = kernel(name, additions, map(device_code.mark, (1, 2)))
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
    arch, wide, name, _, copied = job
    if not wide and copied in (INT8, UINT8):
        return False
    matching = MATCHING.get(name, COPIES[name][0]).format(0)
    references = [(matching,)]
    if wide and copied != UINT16:
        references.append((matching, CLEARED_FLAG))
    found = trace(paths, job, ())
    is_move_allowed = arch == "bh" and wide and copied in MOVABLE
    for reference in references:
        wanted = trace(paths, job, reference)
        if found == wanted:
            return True
        has_right_state = [state for state, _ in found] == [
            state for state, _ in wanted
        ]
        if has_right_state and is_move_allowed and not writes_lower_half(job):
            return True
    return False


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    fuzz.add_tool_arguments(parser)
    args = fuzz.parse_arguments(parser)
    jobs = list(
        itertools.product(("wh", "bh"), (False, True), COPIES, FORMATS, FORMATS)
    )
    with tempfile.TemporaryDirectory() as work:
        checker = fuzz.Checker(args.executable, args.metal, args.sfpi, work)

        def answer(job):
            arch, wide, name, *formats = job
            text = kernel(name)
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
