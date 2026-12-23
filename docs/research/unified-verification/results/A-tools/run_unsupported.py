#!/usr/bin/env python3
"""Find out for which kernels the sanitizer's unsupported() hook stops the build, and at
which build step.

Every kernel is first built without the sanitizer, so a failure below is caused by the
sanitizer alone. The flags match the JIT build, including link-time optimization, unless
a variant says otherwise.

Usage: run_unsupported.py --metal DIR --sfpi DIR --work DIR --out JSON
"""

import argparse
import json
import re
from pathlib import Path

import trisc_build

COMPUTE = "api/compute/"
LTO = ("-flto=1", "-flto-partition=one")
FOLDED = "constexpr uint32_t cb{0};"
RUNTIME = "const uint32_t cb{*reinterpret_cast<volatile uint32_t*>(0x8000)};"
KERNELS = {
    "binary_add": (
        ["compute_kernel_hw_startup.h", "eltwise_binary.h"],
        FOLDED
        + "compute_kernel_hw_startup(cb, cb, cb); add_init(cb, cb); add_tiles(cb, cb,"
        " 0, 0, 0);",
    ),
    "copy_tile": (
        ["tile_move_copy.h"],
        FOLDED + "copy_tile_to_dst_init_short(cb); copy_tile(cb, 0, 0);",
    ),
    "matmul": (
        ["matmul.h"],
        FOLDED + "matmul_init(cb, cb); matmul_tiles(cb, cb, 0, 0, 0);",
    ),
    "bcast_rows": (
        ["bcast.h"],
        FOLDED + "add_bcast_rows_init(cb, cb); add_tiles_bcast_rows(cb, cb, 0, 0, 0);",
    ),
    "reduce": (
        ["reduce.h"],
        FOLDED + "reduce_init<PoolType::SUM, ReduceDim::REDUCE_ROW>(cb, cb, cb); "
        "reduce_tile<PoolType::SUM, ReduceDim::REDUCE_ROW>(cb, cb, 0, 0, 0); "
        "reduce_uninit();",
    ),
    "tilize": (
        ["tilize.h"],
        FOLDED
        + "tilize_init(cb, 2, cb); tilize_block(cb, 2, cb); tilize_uninit(cb, cb);",
    ),
    "fast_tilize": (
        ["tilize.h"],
        FOLDED + "fast_tilize_init(cb, 2, cb); fast_tilize_block(cb, 2, cb); "
        "fast_tilize_uninit(cb, cb, 2);",
    ),
    "pack_untilize": (
        ["pack_untilize.h"],
        FOLDED + "pack_untilize_init<2>(cb, cb); pack_untilize_block<2>(cb, 1, cb); "
        "pack_untilize_uninit(cb);",
    ),
    "untilize": (
        ["untilize.h"],
        FOLDED + "untilize_init(cb); untilize_block(cb, 2, cb); untilize_uninit(cb);",
    ),
    "transpose_folded_16bit": (
        ["transpose.h"],
        FOLDED + "transpose_init(cb); transpose_tile(cb, 0, 0);",
    ),
    "transpose_runtime_cb": (
        ["transpose.h"],
        RUNTIME + "transpose_init(cb); transpose_tile(cb, 0, 0);",
    ),
    "pack_untilize_skip_remap": (
        ["pack_untilize.h"],
        FOLDED
        + "pack_untilize_init_skip_remap<2>(cb, cb); pack_untilize_block<2>(cb, 1, "
        "cb); "
        "pack_untilize_uninit(cb);",
    ),
    "exp": (["eltwise_unary/exp.h"], "exp_tile_init(); exp_tile(0);"),
    "relu": (["eltwise_unary/relu.h"], "relu_tile_init(); relu_tile(0);"),
    "sfpu_binary_add": (
        ["eltwise_binary_sfpu.h"],
        "add_binary_tile_init(); add_binary_tile(0, 1, 0);",
    ),
    "typecast": (
        ["eltwise_unary/typecast.h"],
        "typecast_tile_init<5, 9>(); typecast_tile<5, 9>(0);",
    ),
    "sfpu_never_called": (
        ["eltwise_unary/exp.h"],
        "if constexpr (false) { exp_tile_init(); exp_tile(0); }",
    ),
    "sfpu_behind_runtime_branch": (
        ["eltwise_unary/exp.h"],
        "if (*reinterpret_cast<volatile uint32_t*>(0x8000)) "
        "{ exp_tile_init(); exp_tile(0); }",
    ),
    "pack_relu": (["pack.h"], "PACK((llk_pack_relu_config(ReluConfig::zero())));"),
    "l1_accumulation": (["pack.h"], "pack_reconfig_l1_acc(1);"),
    "dest_section": (
        ["reg_api.h"],
        "tile_regs_acquire(); tile_regs_commit(); tile_regs_wait(); "
        "tile_regs_release();",
    ),
    "reconfig_format": (
        ["reconfig_data_format.h"],
        "reconfig_data_format(0, 1); pack_reconfig_data_format(0, 1);",
    ),
}


def errors(diagnostics):
    names = set(
        re.findall(
            r"error: call to '([\w:]+)' declared with attribute error", diagnostics
        )
    )
    functions = set(re.findall(r"\b_?(?:llk|_sfpu)_\w+(?=[<(])", diagnostics))
    other = [
        line
        for line in diagnostics.splitlines()
        if "error" in line
        and "attribute error" not in line
        and "lto-wrapper" not in line
        and "collect2" not in line
    ]
    return {
        "error_attribute_calls": sorted(names),
        "llk_functions_named_in_diagnostic": sorted(functions),
        "other_errors": other[:2],
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--only",
        nargs="*",
        help="run only these kernels and keep earlier results of the others",
    )
    for option in ("--metal", "--sfpi", "--work", "--out"):
        parser.add_argument(option, type=Path, required=True)
    args = parser.parse_args()
    report = json.loads(args.out.read_text()) if args.only and args.out.exists() else {}
    for arch in ("wormhole", "blackhole"):
        for name, (headers, body) in KERNELS.items():
            if args.only and name not in args.only:
                continue
            entry = {}
            for thread in trisc_build.THREADS:
                source = f"CASE case_0() {{ {body} }}"
                for label, sanitizer, flags in (
                    ("plain", False, LTO),
                    ("sanitizer", True, LTO),
                    ("sanitizer_no_lto", True, ()),
                ):
                    work = args.work / arch / name / f"{thread}_{label}"
                    elf, text = trisc_build.build(
                        args.metal,
                        args.sfpi,
                        arch,
                        thread,
                        source,
                        work,
                        [COMPUTE + h for h in headers],
                        sanitizer=sanitizer,
                        asserts=True,
                        extra_flags=flags,
                    )
                    step = (
                        "built"
                        if elf
                        else "link" if (work / "kernel.o").exists() else "compile"
                    )
                    entry.setdefault(thread, {})[label] = {
                        "result": step,
                        **({} if elf else errors(text)),
                    }
                    if elf is None and label == "plain":
                        entry[thread][label]["diagnostics"] = text[:600]
            report.setdefault(arch, {})[name] = entry
            variants = ("plain", "sanitizer", "sanitizer_no_lto")
            print(
                f"{arch:10s} {name:28s} "
                + " ".join(
                    f"{thread}:{'/'.join(entry[thread][v]['result'] for v in variants)}"
                    for thread in entry
                ),
                flush=True,
            )
    args.out.write_text(json.dumps(report, indent=1) + "\n")


if __name__ == "__main__":
    main()
