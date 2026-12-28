#!/usr/bin/env python3
"""Run reviewed kernels on a Tenstorrent card and compare the tiles that they pack.

usage: run_card.py OUT.json [--only TEXT] [--launches N] [--timeout SECONDS]
                   [--simulator JOBS]

Run it with the Python of a built TT-Metal tree, and set TT_METAL_HOME to this tree. It
needs neither the analyzer nor SFPI, because the runtime compiles the kernels itself.

CASES names every kernel that may run. A case has variants of one kernel. The first one
is the reference, which initializes and cleans up everything. "same" and "differs" say
which tiles the other variants must give, compared with the reference. A reference tile
of zeros is an error, because it proves nothing. Never add a generated kernel, and none
that hangs on a simulator. two_sections_one_release is left out. The card hung when the
kernels of two_sections were launched repeatedly, and only a reset ended that.

Each case runs on core (0, 0) in a process of its own with a time limit. After a timeout
nothing else runs, because the card may need a reset. The exit status is 1 if a case has
another result than CASES says, 3 after a timeout, and 0 otherwise.

--simulator runs JOBS kernels at once on the chip that TT_METAL_SIMULATOR names. Set
TT_METAL_SLOW_DISPATCH_MODE and TT_METAL_DISABLE_SFPLOADMACRO to 1. The simulator ends
the process at an operation that it calls undefined or unsupported, so each kernel gets
a process of its own, and the record gives the reason. The exit status is then 1 if a
kernel gives another tile than CASES says, or is refused although it says "same".
"""

import argparse
import concurrent.futures
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
PAGES = 4
REFUSAL = re.compile(r"(\w+(?:Behavior|Functionality)|TT_FATAL): (.*)")
SPECIAL_BITS = (0x0, 0x1, 0x2, 0x3F, 0x7F, 0x80, 0x81, 0xFF)
SPECIAL_BITS += (0x100, 0x3F80, 0x3FFF, 0x4000, 0x7F7F, 0x7F80, 0x7F81, 0x7FFF)
READER = """
#include "api/dataflow/dataflow_api.h"
constexpr auto kFirst = TensorAccessorArgs<0>();
constexpr auto kSecond = TensorAccessorArgs<kFirst.next_compile_time_args_offset()>();
constexpr auto kThird = TensorAccessorArgs<kSecond.next_compile_time_args_offset()>();
template <class Accessor>
void Send(const Accessor& tiles, uint32_t buffer, uint32_t count) {
    for (uint32_t tile = 0; tile < count; ++tile) {
        cb_reserve_back(buffer, 1);
        noc_async_read_page(tile, tiles, get_write_ptr(buffer));
        noc_async_read_barrier();
        cb_push_back(buffer, 1);
    }
}
void kernel_main() {
    Send(TensorAccessor(kFirst, get_arg_val<uint32_t>(0)), 0, get_arg_val<uint32_t>(3));
    Send(
        TensorAccessor(kSecond, get_arg_val<uint32_t>(1)), 1, get_arg_val<uint32_t>(4));
    Send(TensorAccessor(kThird, get_arg_val<uint32_t>(2)), 2, get_arg_val<uint32_t>(5));
}
"""
WRITER = """
#include "api/dataflow/dataflow_api.h"
void kernel_main() {
    constexpr auto args = TensorAccessorArgs<0>();
    const auto tiles = TensorAccessor(args, get_arg_val<uint32_t>(0));
    for (uint32_t tile = 0; tile < get_arg_val<uint32_t>(1); ++tile) {
        cb_wait_front(16, 1);
        noc_async_write_page(tile, tiles, get_read_ptr(16));
        noc_async_write_barrier();
        cb_pop_front(16, 1);
    }
}
"""
EPILOGUE = """
    tile_regs_wait();
    cb_reserve_back(16, 1);
    pack_tile(0, 16);
    cb_push_back(16, 1);
    tile_regs_release();
}
"""


def labelled(name):
    """Return the text of a kernel of kernels/cases.json."""
    case = json.loads((HERE / "kernels/cases.json").read_text())[name]
    text = (HERE / "kernels" / case["file"]).read_text()
    for old, new in case.get("edits", []):
        assert text.count(old) == 1
        text = text.replace(old, new)
    return text


def edited(name, *edits):
    """Return a kernel of fuzz/regressions with each of `edits` applied once."""
    text = (HERE / f"fuzz/regressions/{name}.cpp").read_text()
    for old, new in edits:
        assert text.count(old) == 1
        text = text.replace(old, new)
    return text


def stored(name, *edits):
    """Return a kernel of fuzz/regressions that packs its first tile at the end."""
    return packed(edited(name, *edits))


def packed(text):
    """Return a kernel that packs its first tile at the end."""
    body = text.rstrip()
    assert body.endswith("}")
    return '#include "api/compute/pack.h"\n' + body[:-1] + EPILOGUE


def variants(good, same=(), differs=()):
    names = {good: "reference", **dict.fromkeys(same, "same")}
    names |= dict.fromkeys(differs, "differs")
    return {name: (labelled(name), wanted) for name, wanted in names.items()}


def cases():
    """Return {name: (variants, inputs, outputs, options)}.

    With a 16-bit destination register, the runtime packs Float32 from the source format
    Float16_b, so pack_init programs the same layout for both.

    `variants` maps a name to (kernel text, "reference", "same" or "differs"). `inputs`
    lists (format, values, tiles) for the buffers 0 to 2, and "scaler" is a tile for
    reductions. `outputs` is the number of tiles in buffer 16.
    """
    pair = [("bfloat16", "ramp", 1), ("bfloat16", "scaler", 1)]
    second = ("    expm1_tile(0);", "    expm1_tile_init();\n    expm1_tile(0);")
    again = "    reconfig_data_format(2, 2);\n"
    broadcast = again, again + "    unary_bcast_init<BroadcastType::COL>(2);\n"
    transpose = again, again + "    transpose_init(2);\n"
    copy = "    reconfig_data_format_srca(0, 2);\n"
    integer = copy, copy + "    copy_init(2);\n"
    early = "    reduce_uninit();\n    pack_tile(0, 16);\n"
    late = early, "    pack_tile(0, 16);\n    reduce_uninit();\n"
    result = {
        "stale edge masks of the packer": (
            variants(
                "reduce_mask_cleared",
                ["reduce_mask_cleared_before_reconfiguration"],
                ["reduce_mask_left", "reduce_mask_cleared_late"],
            ),
            pair,
            2,
            {},
        ),
        "edge masks on a second tile": (
            variants("reduce_mask_two_tiles_cleared", [], ["reduce_mask_two_tiles"]),
            pair,
            2,
            {},
        ),
        "SFPU data registers": (
            variants("running_total_alone", [], ["running_total"]),
            [("bfloat16", "unit", 3)],
            3,
            {},
        ),
        "replay slots of the compiler": (
            variants(
                "compiler_recording_inlined",
                ["compiler_recording_restored"],
                ["compiler_recording"],
            ),
            [("bfloat16", "ramp", 1), ("bfloat16", "ramp", 1)],
            2,
            {},
        ),
        "SFPU address mode": (
            variants("address_modes", [], ["address_modes_moved"]),
            [("bfloat16", "unit", 1)],
            2,
            {},
        ),
        "unpacker after tilize and reduce": (
            variants("tilize_reduce", [], ["tilize_reduce_left"]),
            [("bfloat16", "ramp", 2), ("bfloat16", "scaler", 1)],
            4,
            {},
        ),
        "sign of zero after a reconfiguration": (
            variants("copy_zero_sign", [], ["copy_zero_sign_lost"]),
            [("bfloat16", "negative zero", 1), ("bfloat8_b", "ramp", 0)],
            1,
            {},
        ),
        "equal SFPU constants": (
            {
                "initialized again": (stored("equal_constants", second), "reference"),
                "equal_constants": (stored("equal_constants"), "same"),
            },
            [("bfloat16", "unit", 1)],
            1,
            {},
        ),
    }
    packs = "    pack_tile(0, 16);\n"
    clears = "    reduce_uninit();\n"
    clears_block = "    reduce_block_max_row_uninit(0);\n"
    untilizes = "    pack_untilize_dest<1, 1>(16);\n"
    for name, wanted, edits in (
        ("reduce_over_old_tile", "differs", [late]),
        ("reduce_into_empty_section", "same", [late]),
        ("sum_over_old_tile", "differs", [(clears, ""), (packs, packs + clears)]),
        (
            "reduce_block_over_old_tile",
            "differs",
            [(clears_block, ""), (packs, packs + clears_block)],
        ),
        (
            "untilize_over_old_tile",
            "differs",
            [(clears, ""), (untilizes, untilizes + clears)],
        ),
    ):
        result[name] = (
            {
                "masks until the pack": (edited(name, *edits), "reference"),
                name: (edited(name), wanted),
            },
            [("bfloat16", "ramp", 2), ("bfloat16", "scaler", 1)],
            1,
            {},
        )
    name = "format_after_integer_copy_init"
    result[f"{name}, uint16"] = (
        {
            "initialized again": (stored(name, integer), "reference"),
            name: (stored(name), "differs"),
        },
        [("bfloat16", "ramp", 0), ("bfloat16", "ramp", 0), ("uint16", "bits", 1)],
        1,
        {"output": "uint16"},
    )
    name = "copy_init_of_other_width"
    width = "    copy_init<!DST_ACCUM_MODE>(0);\n", "    copy_init(0);\n"
    for data_format, fill, bits, wanted in (
        ("bfloat16", "fractions", 32, "same"),
        ("bfloat8_b", "fractions", 32, "same"),
        ("float32", "fractions", 32, "same"),
        ("int32", "all bits", 32, "same"),
        ("uint8", "ramp", 32, "same"),
        ("uint16", "bits", 32, "same"),
        ("int8", "signed bytes", 32, "differs"),
        ("bfloat16", "fractions", 16, "same"),
        ("bfloat8_b", "fractions", 16, "same"),
        ("uint16", "bits", 16, "differs"),
    ):
        result[f"{name}, {data_format}, {bits} bits"] = (
            {
                "initialized for the width": (stored(name, width), "reference"),
                name: (stored(name), wanted),
            },
            [(data_format, fill, 1)] + [(data_format, "ramp", 0)] * 2,
            1,
            {"output": data_format, "wide": bits == 32},
        )
    types = "<(uint32_t)DataFormat::UInt16, (uint32_t)DataFormat::UInt32>"
    common = '#include "api/compute/common.h"\n'
    commit = "    tile_regs_commit();\n"
    sign = (
        (common, common + '#include "api/compute/compute_kernel_api.h"\n'),
        (commit, f"    signbit_tile_init();\n    signbit_tile(0);\n{commit}"),
    )
    result[f"{name}, sign of zero, 16 bits"] = (
        {
            "initialized for the width": (stored(name, width, *sign), "reference"),
            name: (stored(name, *sign), "differs"),
        },
        [("bfloat16", "negative zero", 1)],
        1,
        {},
    )
    typecast = (
        (common, common + '#include "api/compute/eltwise_unary/typecast.h"\n'),
        (
            commit,
            f"    typecast_tile_init{types}();\n    typecast_tile{types}(0);\n{commit}",
        ),
    )
    result[f"{name}, uint16 with a typecast"] = (
        {
            "initialized for the width": (stored(name, width, *typecast), "reference"),
            name: (stored(name, *typecast), "differs"),
        },
        [("uint16", "bits", 1)],
        1,
        {"output": "uint32", "wide": True},
    )
    for other in ("bfloat8_b", "bfloat4_b", "float32"):
        same, differs = ["pack_other_format_reconfigured"], ["pack_other_format"]
        if other == "float32":
            same, differs = same + differs, []
        result[f"packer layout of {other}"] = (
            variants("pack_other_format_init_again", same, differs),
            [("bfloat16", "ramp", 1)],
            1,
            {"other": other},
        )
    for data_format, wanted in (("bfloat8_b", "same"), ("uint16", "differs")):
        output = "uint16" if data_format == "uint16" else "bfloat16"
        for name, edit, expected in (
            ("format_after_broadcast_init", broadcast, wanted),
            ("format_after_transpose_init", transpose, "same"),
        ):
            result[f"{name}, {data_format}"] = (
                {
                    "initialized again": (stored(name, edit), "reference"),
                    name: (stored(name), expected),
                },
                [
                    ("bfloat16", "ramp", 0),
                    ("bfloat16", "ramp", 0),
                    (data_format, "bits" if output == "uint16" else "ramp", 1),
                ],
                1,
                {"output": output},
            )
    change = (
        "    MATH((llk_math_reconfig_data_format_srca<DST_ACCUM_MODE, false>(0, 2)));\n"
    )
    for name in ("format_of_broadcast_in_math", "format_of_reduce_in_math"):
        result[f"{name}, uint8"] = (
            {
                "configured for its tiles": (stored(name, (change, "")), "reference"),
                name: (stored(name), "differs"),
            },
            [*pair, ("uint8", "ramp", 0)],
            1,
            {},
        )
    return result | cases_of_sources() | cases_of_arithmetic()


def cases_of_sources():
    """Return the cases for the formats of the sources and the flag for integers.

    The kernels do nothing with the buffer 2 except to configure something for it. The
    host only takes Fp8_e4m3 in rows, so its tiles are pages of 1024 datums.
    """
    result = {}
    everything = "startup(0, 0, 16)"
    reuse_a = "    reconfig_data_format_srca(2);\n", ""
    reuse_b = "startup(0, 2, 16)", everything
    for name, edit, tile, others in (
        ("integer_flag_of_other_source", reuse_b, "bfloat16", ("int32", "uint8")),
        ("integer_flag_of_other_source", reuse_b, "uint16", ("int32",)),
        ("integer_flag_of_other_source_in_transpose", reuse_b, "bfloat16", ("int32",)),
        (
            "integer_flag_cleared_by_other_source",
            ("    reconfig_data_format_srcb(2);\n", ""),
            "uint8",
            ("bfloat16",),
        ),
        (
            "other_format_on_source_a",
            ("startup(2, 0, 16)", everything),
            "bfloat16",
            ("bfloat8_b", "uint8"),
        ),
        ("other_format_on_source_a_of_reuse", reuse_a, "bfloat16", ("uint8",)),
        ("other_format_on_source_b_of_reuse", reuse_b, "bfloat16", ("uint8",)),
    ):
        for other in others:
            is_harmless = other == "bfloat8_b" or tile == "uint16"
            wanted = "same" if is_harmless else "differs"
            result[f"{name}, {tile}, {other}"] = (
                {
                    "configured for its tiles": (stored(name, edit), "reference"),
                    name: (stored(name), wanted),
                },
                [(tile, "ramp", 1), ("bfloat16", "ramp", 0), (other, "ramp", 0)],
                1,
                {"output": tile, "wide": True},
            )
    name = "format_changed_in_unpacker"
    call = """    UNPACK((llk_unpack_reconfig_data_format_srca<
            DST_ACCUM_MODE,
            p_dim_stride_target::IGNORE,
            false>(0)));
"""
    header = '#include "api/compute/common.h"\n'
    both = (
        (call, "    reconfig_data_format_srca(0);\n"),
        (header, header + '#include "api/compute/reconfig_data_format.h"\n'),
    )
    for bits in (16, 32):
        result[f"{name}, {bits} bits"] = (
            {
                "changed in both threads": (stored(name, *both), "reference"),
                name: (stored(name), "same"),
            },
            [("bfloat16", "fractions", 1)] + [("bfloat8_b", "ramp", 0)] * 2,
            1,
            {"wide": bits == 32},
        )
    name, types = "reuse_of_destination", "<EltwiseBinaryReuseDestType::DEST_TO_SRCA>"
    added = (
        (f"    add_reuse_dest_init{types}(0);\n", "    add_init(0, 0);\n"),
        (
            f"    add_reuse_dest_tiles{types}(0, 0, 0);\n",
            "    add_tiles(0, 0, 0, 0, 0);\n",
        ),
    )
    row = "row_broadcast"
    rows = (
        ("startup(0, 0, 16)", "startup(1, 0, 16)"),
        ("cb_wait_front(0, 1);", "cb_wait_front(0, 1);\n    cb_wait_front(1, 1);"),
        ("unary_bcast_init<BroadcastType::ROW>(0)", "add_bcast_rows_init(1, 0)"),
        (
            "unary_bcast<BroadcastType::ROW>(0, 0, 0)",
            "add_tiles_bcast_rows(1, 0, 0, 0, 0)",
        ),
    )
    for data_format, wanted in (
        ("bfloat16", "same"),
        ("uint8", "differs"),
        ("fp8_e4m3", "differs"),
    ):
        output = "uint8" if data_format == "uint8" else "bfloat16"
        options = {"output": output, "wide": True}
        result[f"{name}, {data_format}"] = (
            {
                "read twice from the buffer": (stored(name, *added), "reference"),
                name: (stored(name), wanted),
            },
            [(data_format, "ramp", 1)],
            1,
            options,
        )
        result[f"{row}, {data_format}"] = (
            {
                "added to zeros": (stored(row, *rows), "reference"),
                row: (stored(row), wanted),
            },
            [(data_format, "ramp", 1), (data_format, "negative zero", 1)],
            1,
            options,
        )
    name = "copy_init_of_other_width"
    result[f"{name}, fp8_e4m3, 32 bits"] = (
        {
            "initialized for the width": (
                stored(
                    name,
                    ("    copy_init<!DST_ACCUM_MODE>(0);\n", "    copy_init(0);\n"),
                ),
                "reference",
            ),
            name: (stored(name), "differs"),
        },
        [("fp8_e4m3", "ramp", 1)],
        1,
        {"wide": True},
    )
    return result


def cases_of_arithmetic():
    """Return the cases for formats that an operation cannot read, or not together.

    The buffers 1 and 2 hold the same numbers. Only their formats differ.
    """
    result = {}
    name = "sum_of_two_buffers"
    other_buffer = (
        ("startup(0, 1, 16)", "startup(0, 2, 16)"),
        ("add_init(0, 1);", "add_init(0, 2);"),
        ("add_tiles(0, 1, 0, 0, 0);", "add_tiles(0, 2, 0, 0, 0);"),
        ("cb_wait_front(1, 1);", "cb_wait_front(2, 1);"),
    )
    for other, wanted in (
        ("bfloat8_b", "same"),
        ("uint8", "differs"),
        ("fp8_e4m3", "differs"),
    ):
        result[f"{name}, bfloat16, {other}"] = (
            {
                "both bfloat16": (stored(name, *other_buffer), "reference"),
                name: (stored(name), wanted),
            },
            [("bfloat16", "ramp", 1), (other, "ramp", 1), ("bfloat16", "ramp", 1)],
            1,
            {"wide": True},
        )
    name = "fast_tilize_beside_other_format"
    slow = (
        ("fast_tilize_init(0, 2, 16)", "tilize_init(0, 2, 16)"),
        ("fast_tilize_block(0, 2, 16)", "tilize_block(0, 2, 16)"),
        ("fast_tilize_uninit(0, 16, 2)", "tilize_uninit(0, 16)"),
    )
    for data_format, wanted in (
        ("bfloat16", "same"),
        ("uint16", "differs"),
        ("uint8", "differs"),
    ):
        result[f"{name}, {data_format}"] = (
            {"tilize_block": (edited(name, *slow), "reference")}
            | {name: (edited(name), wanted)},
            [(data_format, "ramp", 2), ("bfloat16", "ramp", 0)]
            + [(data_format, "ramp", 0)],
            2,
            {"output": data_format, "wide": True},
        )
    name = "zero_flag_of_a_copy"
    flag = "    MATH((_configure_src_zero_flag_(true)));\n"
    cleared = flag, flag.replace("true", "false")
    for data_format, wanted in (("bfloat16", "same"), ("fp8_e4m3", "differs")):
        result[f"{name}, {data_format}"] = (
            {
                "cleared": (stored(name, cleared), "reference"),
                name: (stored(name), wanted),
            },
            [(data_format, "ramp with zeros", 1)],
            1,
            {"wide": True},
        )
    return result


def values(kind, tiles):
    """Return the numbers of an input tensor."""
    import torch

    shape = max(tiles, 1), 1, 32, 32
    if kind == "scaler":
        result = torch.zeros(shape)
        result[:, :, (0, 16), :] = 1.0
        return result
    if kind == "negative zero":
        return torch.full(shape, -0.0)
    ramp = torch.arange(1024 * shape[0]).reshape(shape)
    if kind == "all bits":
        return (ramp - 512) * 4194301.0 + ramp * 3.0
    if kind == "signed bytes":
        return ramp % 255 - 127.0
    if kind == "fine":
        return 1 + (ramp * 37 + 1) % 1024 / 1024
    if kind == "spread":
        return (1 + ramp % 128 / 128) * 2.0 ** (ramp // 128 - 4) * (1 - ramp % 2 * 2)
    if kind == "fractions":
        return (ramp - 511.5) / 7
    if kind == "bits":
        patterns = [sign | bits for sign in (0, 0x8000) for bits in SPECIAL_BITS]
        return torch.tensor(patterns)[ramp // 32 % 32]
    if kind == "ramp with zeros":
        return ramp % 13 + 0.0
    return ramp % 13 + 1.0 if kind == "ramp" else ramp % 8 / 8 + 0.125


def launch(name, launches, variant=None):
    """Run the variants of a case and return a record for each of them.

    With `variant`, only this one runs after the reference.
    """
    import ttnn

    texts, *rest = cases()[name]
    if variant:
        texts = {
            key: text
            for key, text in texts.items()
            if key == variant or text[1] == "reference"
        }
    device = ttnn.open_device(device_id=0)
    try:
        return run_case(device, (texts, *rest), launches)
    finally:
        ttnn.close_device(device)


def run_case(device, case, launches):
    """Run the variants of a case on an open device."""
    import torch
    import ttnn

    texts, inputs, outputs, options = case
    core = ttnn.CoreCoord(0, 0)
    cores = ttnn.CoreRangeSet([ttnn.CoreRange(core, core)])
    source = ttnn.KernelDescriptor.SourceType.SOURCE_CODE
    inputs = inputs + [("bfloat16", "ramp", 0)] * (3 - len(inputs))
    output_format = options.get("output", "bfloat16")

    def tensor(data_format, numbers):
        kind = getattr(ttnn, data_format)
        whole = "int" in data_format
        is_tiled = data_format != "fp8_e4m3"
        if not is_tiled:
            numbers = numbers.reshape(-1, 1, 1, 1024)
        return ttnn.from_torch(
            numbers.to(torch.int32 if whole else torch.float32),
            dtype=kind,
            layout=ttnn.TILE_LAYOUT if is_tiled else ttnn.ROW_MAJOR_LAYOUT,
            device=device,
        )

    def buffer(index, data_format, pages=PAGES):
        kind = getattr(ttnn, data_format)
        size = ttnn.Tile([32, 32]).get_tile_size(kind)
        return ttnn.CBDescriptor(
            total_size=pages * size,
            core_ranges=cores,
            format_descriptors=[
                ttnn.CBFormatDescriptor(
                    buffer_index=index, data_format=kind, page_size=size
                )
            ],
        )

    def kernel(text, config, accessors=(), arguments=()):
        runtime = ttnn.RuntimeArgs()
        runtime[0][0] = list(arguments)
        compiled = [
            argument
            for entry in accessors
            for argument in ttnn.TensorAccessorArgs(entry).get_compile_time_args()
        ]
        return ttnn.KernelDescriptor(
            kernel_source=text,
            source_type=source,
            core_ranges=cores,
            compile_time_args=compiled,
            runtime_args=runtime,
            config=config,
        )

    tensors = [tensor(kind, values(fill, count)) for kind, fill, count in inputs]
    addresses = [entry.buffer_address() for entry in tensors]
    counts = [count for _, _, count in inputs]
    result = tensor(output_format, torch.zeros(outputs, 1, 32, 32))
    buffers = [buffer(index, entry[0]) for index, entry in enumerate(inputs)]
    buffers += [buffer(16, output_format)]
    buffers += [buffer(17, options["other"])] if "other" in options else []
    records = {}
    for variant, (text, wanted) in texts.items():
        compute = ttnn.ComputeConfigDescriptor(
            math_fidelity=ttnn.MathFidelity.HiFi4,
            fp32_dest_acc_en=options.get("wide", False),
        )
        program = ttnn.ProgramDescriptor(
            kernels=[
                kernel(
                    READER,
                    ttnn.ReaderConfigDescriptor(),
                    tensors,
                    addresses + counts,
                ),
                kernel(text, compute),
                kernel(
                    WRITER,
                    ttnn.WriterConfigDescriptor(),
                    [result],
                    [result.buffer_address(), outputs],
                ),
            ],
            semaphores=[],
            cbs=buffers,
        )
        runs = []
        for _ in range(launches):
            ttnn.generic_op([*tensors, result], program)
            ttnn.synchronize_device(device)
            runs.append(ttnn.to_torch(result).to(torch.float64))
        records[variant] = describe(runs, wanted)
        if wanted == "reference":
            reference = runs[0]
            proves = all(bool(tile.any()) for tile in reference)
            records[variant]["as_expected"] = proves
        else:
            changed = [
                int((tile != old).sum()) for tile, old in zip(runs[0], reference)
            ]
            records[variant]["elements_that_differ"] = changed
            records[variant]["as_expected"] = any(changed) == (wanted == "differs")
    return records


def describe(runs, wanted):
    """Summarize the tiles of all launches of a kernel."""
    tiles = [
        {
            "first": [float(value) for value in tile.flatten()[:4]],
            "sha256": hashlib.sha256(tile.numpy().tobytes()).hexdigest()[:16],
        }
        for tile in runs[0]
    ]
    equal = all(bool((run == runs[0]).all()) for run in runs)
    return {"expected": wanted, "every_launch_equal": equal, "tiles": tiles}


def simulate(job):
    """Run one variant of a case on a simulator and return its record."""
    name, variant, wanted, launches, timeout = job
    with tempfile.TemporaryDirectory() as directory:
        out = Path(directory, "record.json")
        command = [sys.executable, __file__, out, "--case", name, "--variant", variant]
        command += ["--launches", str(launches)]
        child = subprocess.run(
            command,
            cwd=directory,
            timeout=timeout,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
        )
        if out.exists():
            return json.loads(out.read_text())[variant]
    refusal = REFUSAL.search(child.stdout)
    reason = " ".join(refusal.groups()) if refusal else child.stdout[-500:]
    return {"expected": wanted, "refused": reason, "as_expected": wanted != "same"}


def run_on_simulator(args):
    jobs = [
        (name, variant, wanted, args.launches, args.timeout)
        for name, (texts, *_) in cases().items()
        for variant, (_, wanted) in texts.items()
        if args.only in name
    ]
    with concurrent.futures.ThreadPoolExecutor(args.simulator) as pool:
        records = list(pool.map(simulate, jobs))
    results = {}
    for (name, variant, wanted, *_), record in zip(jobs, records):
        results.setdefault(name, {})[variant] = record
        found = record.get("refused", record.get("elements_that_differ", ""))
        mark = "ok" if record["as_expected"] else "WRONG"
        print(f"{mark:5} {name} | {variant} | {wanted} | {found}")
    args.out.write_text(json.dumps(results, indent=1) + "\n")
    return 0 if all(record["as_expected"] for record in records) else 1


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("out", type=Path)
    parser.add_argument("--only", default="")
    parser.add_argument("--launches", type=int, default=3)
    parser.add_argument("--timeout", type=float, default=90)
    parser.add_argument("--simulator", type=int, metavar="JOBS")
    parser.add_argument("--case", help=argparse.SUPPRESS)
    parser.add_argument("--variant", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.case:
        records = launch(args.case, args.launches, args.variant)
        args.out.write_text(json.dumps(records))
        return 0
    if "TT_METAL_HOME" not in os.environ:
        parser.error("set TT_METAL_HOME")
    if args.simulator:
        if "TT_METAL_SIMULATOR" not in os.environ:
            parser.error("set TT_METAL_SIMULATOR")
        return run_on_simulator(args)
    results = {}
    status = 0
    for name in cases():
        if args.only not in name:
            continue
        part = args.out.with_suffix(".part")
        part.unlink(missing_ok=True)
        command = [sys.executable, __file__, part, "--case", name]
        command += ["--launches", str(args.launches)]
        try:
            child = subprocess.run(
                command,
                timeout=args.timeout,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
            )
        except subprocess.TimeoutExpired:
            results[name] = {"error": f"no end after {args.timeout} s"}
            print(f"{name}: timeout, check the card before the next run")
            status = 3
            break
        if child.returncode or not part.exists():
            results[name] = {"error": child.stdout[-2000:]}
            print(f"{name}: failed\n{child.stdout[-1500:]}")
            status = 1
            continue
        results[name] = json.loads(part.read_text())
        part.unlink()
        for variant, record in results[name].items():
            wrong = not record.get("as_expected", True)
            status = 1 if wrong else status
            changed = record.get("elements_that_differ", "")
            print(
                f"{'WRONG' if wrong else 'ok':5} {name} | {variant} | "
                f"{record['expected']} {changed} | "
                f"stable {record['every_launch_equal']}"
            )
    args.out.write_text(json.dumps(results, indent=1) + "\n")
    return status


if __name__ == "__main__":
    sys.exit(main())
