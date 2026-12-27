#!/usr/bin/env python3
"""Compare the rules for the formats of the sources with the ISA documentation.

usage: source_formats.py --executable PATH [--arch ARCH] [--step N] [--jobs N]
                         [--out OUT.json] [--metal DIR] [--sfpi DIR]

Every kernel reads tiles of one format and configures something for another one: only
the math thread, for SrcA, SrcB or both, or the whole kernel for the source that the
operation does not unpack to. Or the second tile of an operation has the other format,
and everything is configured for the two tiles. All pairs of a format from TILES and one
from NAMES run with each entry of OPERATIONS, on both architectures and with both widths
of the destination register. `--step 8` runs only every eighth kernel.

The oracle is a model of the instructions that the library issues, written after the
pages ELWADD, GMPOOL, MOVA2D, MOVB2D, MOVD2A, MOVD2B, MatrixUnit and SrcASrcB of the ISA
documentation. It sends datums of the format through them. The kernel is right if each
of them arrives as the same number. In one point the model follows the card instead of
ELWADD.md: the format of SrcA does not cut the mantissas in SrcB
(evidence/low-mantissa.json). Three things have no known answer. A row broadcast
into a 32-bit register of Wormhole is undefined unless SrcA has the format Tf32. The
library only configures this for Float32, so the tool must say "undecided" for tiles of
other formats. A maximum of rows with exponents of five bits is right for a scaler of
1.0 that has eight, and otherwise wrong. A tile that is read again from the destination
register may lose three bits of its mantissas, which the oracle ignores.

A tile of Int32 is only used where the math thread broadcasts it in the destination
register. Left out: 8-bit integers with a 16-bit register, because no init makes them
work (evidence/integers-in-narrow-destination.json). Fp8_e4m3 of Blackhole counts as
Lf8, whose encoding it shares.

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
from dataclasses import dataclass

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
MANTISSA_BITS = {1: 10, 2: 7, 4: 10, 5: 7, 9: 7, 10: 2, 30: 10}
TILES = tuple(MANTISSA_BITS)
FLOAT32, TF32, INT32, UINT16, UINT8 = 0, 4, 8, 9, 30
MANTISSA_BITS[INT32] = 7
BROADCASTS = ("ROW", "COL", "SCALAR")
SHORT_EXPONENT = (1, 2, 3, 10, 11, 14)
INTEGER = (8, 14)
TILE_SIZES = {1: 2048, 3: 576, 5: 2048, 7: 576, 8: 4096, 9: 2048}
TILE_SIZES |= {11: 352, 15: 352}
VERDICTS = ("satisfied", "undecided", "violation")
SCENARIOS = ("math A", "math B", "math", "other", "other, own again", "second tile")

ROWS = "<PoolType::SUM, ReduceDim::REDUCE_ROW>"
COLUMNS = "<PoolType::SUM, ReduceDim::REDUCE_COL>"
DATUM = "<PoolType::SUM, ReduceDim::REDUCE_SCALAR>"
TO_A = "<EltwiseBinaryReuseDestType::DEST_TO_SRCA>"
TO_B = "<EltwiseBinaryReuseDestType::DEST_TO_SRCB>"


@dataclass(frozen=True)
class Operation:
    """An operation and what it reads: tiles of a buffer from `tiles`, Dst as `dst`.

    `does` is "compute", "maximum", "copy", or the kind of a broadcast. `swaps` tells
    that the first buffer goes to SrcB and the second one to SrcA.
    """

    init: str
    run: str
    tiles: str
    does: str = "compute"
    dst: str = ""
    swaps: bool = False


def maximum_of(dimension, dst=""):
    kinds = f"<PoolType::MAX, ReduceDim::REDUCE_{dimension}>"
    init, run = f"reduce_init{kinds}(0, 1, 16)", f"reduce_tile{kinds}(0, 1, 0, 0, 0)"
    return Operation(init, run, "ab", "maximum", dst)


def broadcast(kind):
    kinds = f"<BroadcastType::{kind}>"
    init, run = f"unary_bcast_init{kinds}(0)", f"unary_bcast{kinds}(0, 0, 0)"
    return Operation(init, run, "b", kind)


OPERATIONS = {
    "sum": Operation("add_init(0, 1)", "add_tiles(0, 1, 0, 0, 0)", "ab"),
    "broadcast": Operation(
        "mul_bcast_scalar_init(0, 1)", "mul_tiles_bcast_scalar(0, 1, 0, 0, 0)", "ab"
    ),
    "matmul": Operation(
        "matmul_init(0, 1)", "matmul_tiles(0, 1, 0, 0, 0)", "ab", swaps=True
    ),
    "matmul of blocks": Operation(
        "matmul_block_init(0, 1)",
        "matmul_block(0, 1, 0, 0, 0, 0, 1, 1, 1)",
        "ab",
        swaps=True,
    ),
    "column reduction": Operation(
        f"reduce_init{COLUMNS}(0, 1, 16)", f"reduce_tile{COLUMNS}(0, 1, 0, 0, 0)", "ab"
    ),
    "row reduction": Operation(
        f"reduce_init{ROWS}(0, 1, 16)",
        f"reduce_tile{ROWS}(0, 1, 0, 0, 0)",
        "ab",
        swaps=True,
    ),
    "reduction to a datum": Operation(
        f"reduce_init{DATUM}(0, 1, 16)",
        f"reduce_tile{DATUM}(0, 1, 0, 0, 0)",
        "ab",
        dst="b",
    ),
    "maximum of columns": maximum_of("COL"),
    "maximum of rows": maximum_of("ROW", "b"),
    "maximum of a tile": maximum_of("SCALAR", "b"),
    "sum with Dst as SrcA": Operation(
        f"add_reuse_dest_init{TO_A}(0)",
        f"add_reuse_dest_tiles{TO_A}(0, 0, 0)",
        "b",
        dst="a",
    ),
    "sum with Dst as SrcB": Operation(
        f"add_reuse_dest_init{TO_B}(0)",
        f"add_reuse_dest_tiles{TO_B}(0, 0, 0)",
        "a",
        dst="b",
    ),
    "copy": Operation("copy_init(0)", "copy_tile(0, 0, 0)", "a", "copy"),
    "transpose": Operation("transpose_init(0)", "transpose_tile(0, 0, 0)", "a", "copy"),
    "tilize": Operation("tilize_init(0, 1, 16)", "tilize_block(0, 1, 16)", "a", "copy"),
    "row of SrcB": broadcast("ROW"),
    "column of SrcB": broadcast("COL"),
    "datum of SrcB": broadcast("SCALAR"),
}
KERNEL = """#include "api/compute/bcast.h"
#include "api/compute/common.h"
#include "api/compute/eltwise_binary.h"
#include "api/compute/matmul.h"
#include "api/compute/reconfig_data_format.h"
#include "api/compute/reduce.h"
#include "api/compute/tile_move_copy.h"
#include "api/compute/tilize.h"
#include "api/compute/transpose.h"

void kernel_main() {{
    compute_kernel_hw_startup({a}, {b}, 16);
    {change}
    {init};
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    tile_regs_acquire();
    {run};
    tile_regs_commit();
    cb_pop_front(0, 1);
    cb_pop_front(1, 1);
}}
"""


@dataclass(frozen=True)
class Unit:
    """What the instructions of the math thread depend on.

    `a` and `b` are the formats of the sources: from the registers of the math thread on
    Wormhole, and from the unpackers on Blackhole.
    """

    arch: str
    wide: bool
    a: int
    b: int
    integer: bool
    keeps_zeros: bool


def buffer_of(data_format):
    """Return the entry of a buffer in the formats for a Checker.

    The unpacker turns Float32 into Tf32. No buffer holds Tf32 itself.
    """
    if data_format == TF32:
        return FLOAT32, 4096, TF32
    return data_format, TILE_SIZES.get(data_format, 1088)


def is_short(data_format):
    return data_format & 15 in SHORT_EXPONENT


def is_integer(data_format):
    return data_format & 15 in INTEGER


def number(datum, data_format):
    """Return the number that a datum (mantissa and exponent) of the format means."""
    mantissa, exponent = datum
    if is_integer(data_format):
        return "integer", mantissa
    return "float", mantissa, exponent - (15 if is_short(data_format) else 127)


def datums(data_format):
    """Yield datums of the format as the unpacker writes them, without their signs.

    The hardware selects and moves bits, so one datum for each bit is enough. A tile of
    Int32 goes through a source in halves of 16 bits, which look like Float16_b.
    """
    bits = MANTISSA_BITS[data_format]
    unused = 10 - bits
    exponents = [1 << bit for bit in range(5 if is_short(data_format) else 8)]
    exponents += [31] if is_short(data_format) else [254]
    if data_format == UINT8:
        exponents = [16]
    if data_format == UINT16:
        exponents += [0]
    for mantissa in [0, *(1 << bit for bit in range(bits)), (1 << bits) - 1]:
        for exponent in exponents:
            yield mantissa << unused, exponent


def truncate(unit, datum, data_format):
    """Apply TruncateSrc of MatrixUnit.md."""
    mantissa, exponent = datum
    if unit.arch == "wh":
        if is_short(data_format):
            exponent &= 31
        if data_format & 15 not in (1, 2, 4, 10, 14):
            mantissa &= ~7
    return mantissa, exponent


def compute(unit, datum, source):
    """Return the number that ELWADD, MVMUL or GAPOOL reads from a source."""
    mantissa, exponent = truncate(unit, datum, getattr(unit, source))
    if unit.integer:
        return ("integer", mantissa if exponent else 0) if unit.wide else None
    if is_short(unit.a):
        return "float", mantissa, (exponent & 31) - 15
    return "float", mantissa, exponent - 127


def move(unit, datum, source, tile, to_lower_half=False):
    """Return the number that MOVA2D or MOVB2D writes for a reader of the format."""
    mantissa, exponent = truncate(unit, datum, getattr(unit, source))
    selected = getattr(unit, source) if unit.arch == "bh" else unit.a
    if unit.arch == "bh" and unit.wide:
        selected = TF32
    if not unit.keeps_zeros and exponent == 0:
        mantissa = 0
    is_datum_wide = selected == TF32
    if (is_datum_wide or to_lower_half) != (unit.wide or unit.integer):
        return None
    if is_datum_wide and to_lower_half and unit.arch == "wh":
        return None
    if unit.wide:
        return "float", mantissa, exponent - 127
    has_long_exponent = unit.integer or not is_short(selected)
    if has_long_exponent == is_short(tile):
        return None
    if has_long_exponent:
        return "float", mantissa & ~7, exponent - 127
    return "float", mantissa, (exponent & 31) - 15


def read_back(unit, datum, source, tile):
    """Return the datum that MOVD2A or MOVD2B gives a source for one of Dst."""
    mantissa, exponent = datum
    selected = getattr(unit, source) if unit.arch == "bh" else unit.a
    if unit.wide:
        if is_integer(tile):
            return 0, 0
        exponent = number(datum, tile)[2] + 127
    if unit.wide or not is_short(tile):
        bits = mantissa >> 3 << 8 | exponent
    else:
        bits = mantissa << 5 | exponent
    if is_short(selected):
        return bits >> 5, bits & 31
    return bits >> 8 << 3, bits & 255


def maximum(unit, datum, scaler):
    """Return the number that GMPOOL writes for a datum if the scaler is 1.0."""
    mantissa, exponent = truncate(unit, datum, unit.a)
    one = 16 if is_integer(scaler) else 15 if is_short(scaler) else 127
    scale = truncate(unit, (0, one), unit.b)[1]
    if unit.integer:
        return ("integer", mantissa & ~7) if unit.wide else None
    if is_short(unit.a):
        exponent, scale = exponent & 31, scale & 31
        mantissa &= ~7 if unit.wide else ~0
    if unit.wide or not is_short(unit.a):
        return "float", mantissa, (exponent + scale - 127) % 256 - 127
    return "float", mantissa, (exponent + scale - 15) % 32 - 15


def without_low_bits(value):
    return value and (value[0], value[1] & ~7, *value[2:])


def arrives(unit, operation, tile, datum):
    """Whether the operation works with this datum of its tiles."""
    source = operation.tiles[0]
    wanted = number(datum, tile)
    if tile == INT32:
        return truncate(unit, datum, unit.b) == datum if unit.arch == "wh" else True
    if operation.does in ("compute", "maximum") and tile == UINT16:
        return False
    if operation.does == "maximum" and maximum(unit, datum, tile) != wanted:
        return False
    if operation.does in ("compute", "maximum"):
        if operation.dst:
            reused = read_back(unit, datum, operation.dst, tile)
            found = without_low_bits(compute(unit, reused, operation.dst))
            if found != without_low_bits(wanted):
                return False
        if operation.does == "maximum":
            return True
        return all(compute(unit, datum, entry) == wanted for entry in operation.tiles)
    if operation.does == "copy":
        adds = (unit.wide and tile != UINT16) or tile == UINT8
        is_half = unit.wide and tile == UINT16
        moves = functools.partial(move, to_lower_half=is_half)
    else:
        adds = operation.does != "ROW" and tile != UINT16
        moves = move
        if unit.wide and tile == UINT16:
            is_wormhole = unit.arch == "wh"
            unit = Unit(
                unit.arch, True, TF32 if is_wormhole else unit.a, unit.b, False, True
            )
    if adds:
        return compute(unit, datum, source) == wanted
    return moves(unit, datum, source, tile) == wanted


def source_of(operation, tile):
    """Return the source whose unpacker reads the tile.

    Unpacker A writes tiles of 32-bit formats to the destination register.
    """
    return "a" if tile == INT32 else operation.tiles


def unit_of(arch, wide, operation, scenario, tile, other):
    """Return the state that the kernel of KERNEL leaves for the math thread."""
    if scenario == "second tile":
        registers = unpackers = (other, tile) if operation.swaps else (tile, other)
        integer = is_integer(tile) or is_integer(other)
    elif scenario.startswith("other"):
        a, b = (tile, other) if source_of(operation, tile) == "a" else (other, tile)
        registers = unpackers = a, b
        integer = is_integer(tile)
        integer |= scenario == "other" and is_integer(other)
    else:
        changed = scenario[-1] if scenario[-1] in "AB" else "AB"
        registers = tuple(other if name in changed else tile for name in "AB")
        unpackers = tile, tile
        integer = is_integer(other)
    keeps_zeros = UINT16 in registers or operation.run.startswith("copy_tile")
    sources = registers if arch == "wh" else unpackers
    return Unit(arch, wide, *sources, integer, keeps_zeros)


def works_with_both(unit, operation, tile, other):
    """Whether an operation works with tiles of two formats in the buffers 0 and 1."""
    if {tile, other} & {UINT16, INT32}:
        return False
    formats = (other, tile) if operation.swaps else (tile, other)
    if operation.does == "maximum":
        return all(
            maximum(unit, datum, other) == number(datum, tile) for datum in datums(tile)
        )
    return all(
        compute(unit, datum, source) == number(datum, data_format)
        for source, data_format in zip("ab", formats)
        for datum in datums(data_format)
    )


@functools.lru_cache(None)
def wanted_verdict(arch, wide, name, scenario, tile, other):
    operation = OPERATIONS[name]
    unit = unit_of(arch, wide, operation, scenario, tile, other)
    if scenario == "second tile" and tile != other:
        if name == "maximum of rows" and is_short(tile) and not is_integer(tile):
            if not is_short(other) and other not in (UINT16, INT32):
                return "undecided"
        both = works_with_both(unit, operation, tile, other)
        first = Unit(arch, wide, tile, tile, is_integer(tile), False)
        alone = all(arrives(first, operation, tile, datum) for datum in datums(tile))
        return "satisfied" if both and alone else "violation"
    is_row = operation.does == "ROW" and tile not in (UINT16, TF32, INT32)
    if arch == "wh" and wide and is_row:
        exact = all(truncate(unit, datum, unit.b) == datum for datum in datums(tile))
        return "undecided" if exact else "violation"
    right = all(arrives(unit, operation, tile, datum) for datum in datums(tile))
    return "satisfied" if right else "violation"


def kernel(name, scenario, tile):
    """Return the text for a tile in the buffers 0 and 1 and the other format in 2."""
    operation = OPERATIONS[name]
    a, b, change = (1, 0, "") if operation.swaps else (0, 1, "")
    if scenario == "second tile":
        pass
    elif scenario.startswith("other"):
        source = source_of(operation, tile)
        a, b = (0, 2) if source == "a" else (2, 0)
        if scenario != "other":
            change = f"reconfig_data_format_src{source}(0);"
    else:
        old, last = "<DST_ACCUM_MODE, false>", scenario[-1].lower()
        if last in "ab":
            change = f"MATH((llk_math_reconfig_data_format_src{last}{old}(2)));"
        else:
            change = f"MATH((llk_math_reconfig_data_format{old}(2, 2)));"
    return KERNEL.format(
        a=a, b=b, change=change, init=operation.init, run=operation.run
    )


def all_jobs(archs):
    """Yield every combination that is worth a kernel."""
    for arch, wide, name, scenario, tile, other in itertools.product(
        archs, (False, True), OPERATIONS, SCENARIOS, (*TILES, INT32), NAMES
    ):
        needs_wide = {tile, other} & {TF32} or tile in (UINT8, INT32)
        is_binary = OPERATIONS[name].tiles == "ab"
        if needs_wide and not wide:
            continue
        if tile == INT32 and OPERATIONS[name].does not in BROADCASTS:
            continue
        if scenario == "second tile":
            if not is_binary or other not in (*TILES, INT32):
                continue
            if other == UINT8 and not wide:
                continue
        if is_binary and scenario.startswith("other"):
            continue
        if scenario == "math" and tile != UINT16:
            continue
        if scenario == "other, own again" and not is_integer(other):
            continue
        yield arch, wide, name, scenario, tile, other


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    fuzz.add_tool_arguments(parser)
    parser.add_argument("--arch", choices=("wh", "bh"))
    parser.add_argument("--step", type=int, default=1)
    args = fuzz.parse_arguments(parser)
    archs = (args.arch,) if args.arch else ("wh", "bh")
    jobs = list(all_jobs(archs))[:: args.step]
    with tempfile.TemporaryDirectory() as work:
        checker = fuzz.Checker(args.executable, args.metal, args.sfpi, work)

        def answer(job):
            arch, wide, name, scenario, tile, other = job
            second = other if scenario == "second tile" else tile
            formats = {
                buffer: buffer_of(number)
                for buffer, number in ((0, tile), (1, second), (2, other))
            }
            roles = ("math", "unpack") if scenario.startswith("other") else ("math",)
            text = kernel(name, scenario, tile)
            answers = checker.answer(text, f"{arch}-off", roles, formats, wide)
            verdicts = [
                entry.result.get("properties", {}).get("configuration", entry.error)
                for entry in answers.values()
            ]
            unknown = [verdict for verdict in verdicts if verdict not in VERDICTS]
            return unknown[0] if unknown else max(verdicts, key=VERDICTS.index)

        with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
            answers = list(pool.map(answer, jobs))
    records = [
        {
            "arch": arch,
            "destination": "32 bits" if wide else "16 bits",
            "operation": name,
            "configured": scenario,
            "tile": NAMES[tile],
            "other": NAMES[other],
            "wanted": wanted_verdict(arch, wide, name, scenario, tile, other),
            "verdict": verdict,
        }
        for (arch, wide, name, scenario, tile, other), verdict in zip(jobs, answers)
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
