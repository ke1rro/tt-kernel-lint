#!/usr/bin/env python3
"""Compare the rule for the format of SrcA with the ISA documentation.

usage: source_formats.py --executable PATH [--jobs N] [--out OUT.json]
                         [--metal DIR] [--sfpi DIR]

Every kernel configures the math unit for one format and reads tiles of another one
from SrcA. All pairs of formats run with each operation of OPERATIONS on both
architectures.

The oracle applies what MatrixUnit.md (TruncateSrc) and MVMUL.md (SrcAStyle) say to
every datum that the unpacker can write for the format of the tile. The configuration is
wrong if the unit reads one of them as another number. On Blackhole the unpacker passes
the format on, so only the flag for integers matters. The oracle ignores SrcB.

The exit status is 1 if an answer is wrong, 2 for a usage error, and 0 otherwise.
"""

import argparse
import collections
import concurrent.futures
import itertools
import json
import sys
import tempfile

import fuzz

NAMES = {
    1: "Float16",
    2: "Bfp8",
    3: "Bfp4",
    4: "Tf32",
    5: "Float16_b",
    6: "Bfp8_b",
    7: "Bfp4_b",
    8: "Int32",
    9: "UInt16",
    10: "Lf8",
    11: "Bfp2",
    14: "Int8",
    15: "Bfp2_b",
    30: "UInt8",
}
MANTISSA_BITS = {1: 10, 2: 7, 3: 3, 4: 10, 5: 7, 6: 7, 7: 3, 9: 7, 10: 2, 11: 1}
MANTISSA_BITS |= {14: 10, 15: 1, 30: 10}
SHORT_EXPONENT = (1, 2, 3, 10, 11, 14)
INTEGER = (8, 14)
TILE_SIZES = {1: 2048, 3: 576, 4: 4096, 5: 2048, 7: 576, 8: 4096, 9: 2048}
TILE_SIZES |= {11: 352, 15: 352}

ROWS = "<PoolType::SUM, ReduceDim::REDUCE_ROW>"
COLUMNS = "<PoolType::SUM, ReduceDim::REDUCE_COL>"
TO_A = "<EltwiseBinaryReuseDestType::DEST_TO_SRCA>"
TO_B = "<EltwiseBinaryReuseDestType::DEST_TO_SRCB>"
OPERATIONS = {
    "sum": (0, "add_init(0, 1)", "add_tiles(0, 1, 0, 0, 0)"),
    "broadcast": (
        0,
        "mul_bcast_scalar_init(0, 1)",
        "mul_tiles_bcast_scalar(0, 1, 0, 0, 0)",
    ),
    "matmul": (1, "matmul_init(0, 1)", "matmul_tiles(0, 1, 0, 0, 0)"),
    "column reduction": (
        0,
        f"reduce_init{COLUMNS}(0, 1, 16)",
        f"reduce_tile{COLUMNS}(0, 1, 0, 0, 0)",
    ),
    "row reduction": (
        1,
        f"reduce_init{ROWS}(0, 1, 16)",
        f"reduce_tile{ROWS}(0, 1, 0, 0, 0)",
    ),
    "sum with Dst as SrcA": (
        0,
        f"add_reuse_dest_init{TO_A}(0)",
        f"add_reuse_dest_tiles{TO_A}(0, 0, 0)",
    ),
    "sum with Dst as SrcB": (
        0,
        f"add_reuse_dest_init{TO_B}(0)",
        f"add_reuse_dest_tiles{TO_B}(0, 0, 0)",
    ),
}
KERNEL = """#include "api/compute/bcast.h"
#include "api/compute/common.h"
#include "api/compute/eltwise_binary.h"
#include "api/compute/matmul.h"
#include "api/compute/reconfig_data_format.h"
#include "api/compute/reduce.h"

void kernel_main() {{
    compute_kernel_hw_startup({source}, {other}, 16);
    {init};
    MATH((llk_math_reconfig_data_format_srca<DST_ACCUM_MODE, false>({source}, 2)));
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    tile_regs_acquire();
    {operation};
    tile_regs_commit();
    cb_pop_front(0, 1);
    cb_pop_front(1, 1);
}}
"""


def datums(data_format):
    """Yield the mantissas (ten bits) and exponents (eight) that the unpacker can write.

    The sign is left out, because every format keeps it.
    """
    unused = 10 - MANTISSA_BITS[data_format]
    if data_format & 15 == 14:
        exponents = (16,)
    else:
        exponents = range(1, 32 if data_format in SHORT_EXPONENT else 256)
    for mantissa in range(1 << MANTISSA_BITS[data_format]):
        for exponent in exponents:
            yield mantissa << unused, exponent


def read(datum, data_format):
    """Return the number that the FPU of Wormhole reads if it is set to the format."""
    mantissa, exponent = datum
    short = data_format in SHORT_EXPONENT
    if data_format not in (1, 2, 4, 10, 14):
        mantissa &= ~7
    if short:
        exponent &= 31
    if data_format in INTEGER:
        return "integer", mantissa if exponent else 0
    return "float", mantissa, exponent - (15 if short else 127)


def is_right(arch, operation, configured, actual):
    """Whether the unit reads every datum of the format `actual` as it should."""
    unit, tile = configured & 15, actual & 15
    if arch == "bh" or operation == "sum with Dst as SrcA":
        return (unit in INTEGER) == (tile in INTEGER)
    return all(read(datum, unit) == read(datum, tile) for datum in datums(actual))


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    fuzz.add_tool_arguments(parser)
    args = fuzz.parse_arguments(parser)
    pairs = list(itertools.product(NAMES, MANTISSA_BITS))
    jobs = list(itertools.product(("wh", "bh"), OPERATIONS, pairs))
    with tempfile.TemporaryDirectory() as work:
        checker = fuzz.Checker(args.executable, args.metal, args.sfpi, work)

        def answer(job):
            arch, name, (configured, actual) = job
            source, init, operation = OPERATIONS[name]
            text = KERNEL.format(
                source=source, other=1 - source, init=init, operation=operation
            )
            formats = {
                buffer: (number, TILE_SIZES.get(number, 1088))
                for buffer, number in ((2, configured), (source, actual))
            }
            result = checker.answer(text, f"{arch}-off", ("math",), formats)["math"]
            properties = result.result.get("properties", {})
            return properties.get("configuration", result.error or result.outcome)

        with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
            answers = list(pool.map(answer, jobs))
    records = []
    for (arch, name, (configured, actual)), verdict in zip(jobs, answers):
        wanted = "satisfied"
        if not is_right(arch, name, configured, actual):
            wanted = "violation"
        records.append(
            {
                "arch": arch,
                "operation": name,
                "configured": NAMES[configured],
                "actual": NAMES[actual],
                "wanted": wanted,
                "verdict": verdict,
            }
        )
    wrong = [record for record in records if record["verdict"] != record["wanted"]]
    counts = collections.Counter(
        (r["arch"], r["wanted"], r["verdict"]) for r in records
    )
    print(f"{len(records)} kernels, {len(wrong)} wrong answers")
    for (arch, wanted, verdict), count in sorted(counts.items()):
        print(f"{count:6} {arch} | {wanted} wanted | {verdict}")
    for record in wrong[:20]:
        print(*record.values(), sep=" | ")
    if args.out:
        args.out.write_text(json.dumps(records, indent=1) + "\n")
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main())
