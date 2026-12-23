#!/usr/bin/env python3
"""Run correct kernels written with the public Compute API and record what the sanitizer
and LLK_ASSERT report.

Each kernel follows the documented call order: hardware startup, init, execute, uninit
where one exists. A report is therefore a false positive of the monitor, unless the
Compute API itself is wrong. Operand mapping rules that the API documents are respected:
matmul starts with SrcOrder::Reverse, and row reduction reconfigures to (scaler, input)
first. The kernels are compiled for every thread and interpreted on the host, as in
run_hook_experiments.py.

Usage: run_api_kernels.py --metal DIR --sfpi DIR --work DIR --out JSON
"""

import argparse
import json
from pathlib import Path

import trisc_build
from run_hook_experiments import CB, Harness

START2, START3 = (
    "compute_kernel_hw_startup({a}, {o});",
    "compute_kernel_hw_startup({a}, {b}, {o});",
)
BCAST = "BroadcastType::COL"
KERNELS = {
    "copy_tile": (START2, "copy_init({a});", "copy_tile({a}, 0, 0);"),
    "add": (START3, "add_init({a}, {b});", "add_tiles({a}, {b}, 0, 0, 0);"),
    "add_then_mul": (
        START3,
        "add_init({a}, {b});",
        "add_tiles({a}, {b}, 0, 0, 0);",
        "mul_init({a}, {b});",
        "mul_tiles({a}, {b}, 0, 0, 0);",
    ),
    "add_bcast_rows": (
        START3,
        "add_bcast_rows_init({a}, {b});",
        "add_tiles_bcast_rows({a}, {b}, 0, 0, 0);",
    ),
    "add_bcast_scalar": (
        START3,
        "add_bcast_scalar_init({a}, {b});",
        "add_tiles_bcast_scalar({a}, {b}, 0, 0, 0);",
    ),
    "unary_bcast_col": (
        START2,
        f"unary_bcast_init<{BCAST}>({{a}});",
        f"unary_bcast<{BCAST}>({{a}}, 0, 0);",
        f"unary_bcast_uninit<{BCAST}>({{a}});",
    ),
    "unary_bcast_col_other_srcb": (
        START3,
        f"unary_bcast_init<{BCAST}>({{b}});",
        f"unary_bcast<{BCAST}>({{b}}, 0, 0);",
    ),
    "transpose": (START2, "transpose_init({a});", "transpose_tile({a}, 0, 0);"),
    "matmul": (
        "compute_kernel_hw_startup<SrcOrder::Reverse>({a}, {b}, {o});",
        "matmul_init({a}, {b});",
        "matmul_tiles({a}, {b}, 0, 0, 0);",
    ),
    "reduce_row": (
        START3 + " reconfig_full_operand({b}, {a});",
        "reduce_init<PoolType::SUM, ReduceDim::REDUCE_ROW>({a}, {b}, {o});",
        "reduce_tile<PoolType::SUM, ReduceDim::REDUCE_ROW>({a}, {b}, 0, 0, 0);",
        "reduce_uninit();",
    ),
    "tilize": (
        START2,
        "tilize_init({a}, 2, {o});",
        "tilize_block({a}, 2, {o});",
        "tilize_uninit({a}, {o});",
    ),
    "tilize_then_copy": (
        START2,
        "tilize_init({a}, 2, {o});",
        "tilize_block({a}, 2, {o});",
        "tilize_uninit({a}, {o});",
        "copy_init({a});",
        "copy_tile({a}, 0, 0); pack_tile(0, {o});",
    ),
    "pack_tile": (
        START2,
        "copy_init({a});",
        "copy_tile({a}, 0, 0); pack_tile(0, {o});",
    ),
    "copy_a_reconfigure_copy_b": (
        START2,
        "copy_init({a});",
        "copy_tile({a}, 0, 0);",
        "reconfig_full_operand({b}, {b}); copy_init({b});",
        "copy_tile({b}, 0, 0);",
    ),
    "add_reconfigure_add": (
        "compute_kernel_hw_startup({a}, {a}, {o});",
        "add_init({a}, {a});",
        "add_tiles({a}, {a}, 0, 0, 0);",
        "reconfig_full_operand({b}, {b}); add_init({b}, {b});",
        "add_tiles({b}, {b}, 0, 0, 0);",
    ),
}
HEADERS = [
    "compute_kernel_hw_startup.h",
    "tile_move_copy.h",
    "eltwise_binary.h",
    "bcast.h",
    "transpose.h",
    "matmul.h",
    "reduce.h",
    "tilize.h",
    "pack.h",
    "reconfig_data_format.h",
]
PAIRS = {
    "same_format": ("base", "base"),
    "b_other_family_format": ("base", "float16_a"),
    "b_bfp8": ("base", "same_family_format"),
    "b_one_face": ("base", "one_face"),
}
SINGLE_INPUT = {
    "tilize",
    "tilize_then_copy",
    "copy_tile",
    "transpose",
    "unary_bcast_col",
    "pack_tile",
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("--metal", "--sfpi", "--work", "--out"):
        parser.add_argument(option, type=Path, required=True)
    args = parser.parse_args()
    harness, report = Harness(args.metal, args.sfpi, args.work), []
    for arch in ("wormhole", "blackhole"):
        for thread in trisc_build.THREADS:
            family = {
                "thread": thread,
                "includes": [f"api/compute/{header}" for header in HEADERS],
            }
            kernels = {}
            for name, steps in KERNELS.items():
                for pair, (a, b) in PAIRS.items():
                    if name in SINGLE_INPUT and pair != "same_format":
                        continue
                    kernels[name, pair] = [
                        step.format(a=CB[a], b=CB[b], o=CB["base"]) for step in steps
                    ]
            for (name, pair), run in harness.run(
                arch, f"api_{thread}", family, kernels
            ).items():
                report.append(
                    {
                        "arch": arch,
                        "thread": thread,
                        "kernel": name,
                        "operands": pair,
                        "steps": kernels[name, pair],
                        "sanitizer": run.sanitizer,
                        "llk_assert": run.asserts,
                        "unmodelled": run.unmodelled,
                    }
                )
        rows = [row for row in report if row["arch"] == arch]
        print(
            arch,
            "kernels",
            len(rows),
            "with sanitizer reports",
            sum(bool(row["sanitizer"]) for row in rows),
            flush=True,
        )
    args.out.write_text(json.dumps(report, indent=1) + "\n")
    for row in report:
        if row["sanitizer"] or row["llk_assert"]:
            print(
                row["arch"][:2],
                row["thread"],
                row["kernel"],
                row["operands"],
                row["sanitizer"],
                row["llk_assert"],
            )


if __name__ == "__main__":
    main()
