"""Attach contract statements to LLK functions without editing TT-Metal.

usage: attach.py TT_METAL_ROOT {wormhole,blackhole} OUT_DIR [SFPU_CONTRACTS.json]
[--as-published]

Copies the headers named in STATEMENTS to OUT_DIR, inserts each statement at the start
of the function body and writes
OUT_DIR/overlay.tsv with one "original path, annotated path" pair per line. The script
fails when a function is missing
or no longer has the parameters that its statement uses, so that upstream changes are
noticed.
SFPU_CONTRACTS.json is the output of derive.py. Its contracts are attached to the
compute API functions of the same name.
With --as-published the hooks of the library are taken as they are, false positives
included. See REPAIRS.
"""

import argparse
import collections
import json
import re
from pathlib import Path

from derive import FPU_OWNER

DEST = "get_dest_max_tiles<DST_SYNC_MODE, DST_ACCUM_MODE, DstTileShape::Tile32x32>()"
SECTION = "ttc::DestSection"
READ = "ttc::ReadableTiles"
WRITE = "ttc::WritableTiles"

FPU_REPLAY = "ttc::kFpuOwner, ttc::kUpperReplay"
REDUCE_REPLAY = (
    "ttc::kFpuOwner, dim == ckernel::ReduceDim::REDUCE_ROW && "
    "type != ckernel::PoolType::MAX ? ttc::kUpperReplay : 0"
)
STATEMENTS = {
    "llk_math_common.h": {
        "_llk_math_wait_for_dest_available_": [
            f"window_open<{SECTION}>(0, {DEST.replace('DST_SYNC_MODE', 'Dst')})"
        ],
        "_llk_math_dest_section_done_": [f"window_drop<{SECTION}>(0)"],
    },
    "llk_pack_common.h": {
        "_llk_packer_wait_for_math_done_": [f"window_open<{SECTION}>(0, {DEST})"],
        "_llk_pack_dest_section_done_": [f"window_drop<{SECTION}>(0)"],
    },
    "llk_math_binary_api.h": {
        "llk_math_eltwise_binary": [f"window_use<{SECTION}>(0, dst_index)"]
    },
    "llk_math_unary_datacopy_api.h": {
        "llk_math_eltwise_unary_datacopy": [f"window_use<{SECTION}>(0, dst_index)"]
    },
    "llk_math_reduce_api.h": {
        "llk_math_reduce": [f"window_use<{SECTION}>(0, dst_index)"]
    },
    "llk_math_matmul_api.h": {
        "llk_math_matmul": [f"window_cover<{SECTION}>(0, dst_index + ct_dim * rt_dim)"]
    },
    "llk_math_eltwise_sfpu_common.h": {
        "_llk_math_eltwise_sfpu_start_": [f"window_use<{SECTION}>(0, dst_index)"]
    },
    "llk_math_eltwise_binary_sfpu_params.h": {
        "_llk_math_eltwise_binary_sfpu_params_": [
            f"window_use<{SECTION}>(0, {name})"
            for name in ("dst_index_in0", "dst_index_in1", "dst_index_out")
        ]
    },
    "llk_math_eltwise_ternary_sfpu_params.h": {
        "_llk_math_eltwise_ternary_sfpu_params_": [
            f"window_use<{SECTION}>(0, {name})"
            for name in (
                "dst_index_in0",
                "dst_index_in1",
                "dst_index_in2",
                "dst_index_out",
            )
        ]
    },
    "llk_pack_tile_api.h": {
        "llk_pack": [
            f"window_use<{SECTION}>(0, tile_index)",
            f"window_use<{WRITE}>(output, output_tile_index)",
        ],
        "llk_matmul_pack": [
            f"window_cover<{SECTION}>(0, start_tile_index + ntiles)",
            f"window_cover<{WRITE}>"
            "(output, out_of_order_output ? output_tile_index + 1 : ntiles)",
        ],
    },
    "llk_pack_rows_api.h": {
        "llk_pack_rows": [
            f"window_use<{SECTION}>(0, dst_index)",
            f"window_use<{WRITE}>(output, output_index)",
        ]
    },
    "llk_pack_untilize_api.h": {
        "llk_pack_untilize": [
            f"window_cover<{SECTION}>(0, tile_dst_rt_offset + tile_dst_ct_offset + "
            "block_rt_dim * block_ct_dim)",
            f"window_use<{WRITE}>(output, 0)",
        ]
    },
    "llk_io_unpack.h": {
        "llk_wait_tiles": [f"window_open<{READ}>(operand, num_tiles)"],
        "llk_pop_tiles": [f"window_close<{READ}>(operand, num_tiles)"],
    },
    "llk_io_pack.h": {
        "llk_wait_for_free_tiles": [f"window_open<{WRITE}>(operand, num_tiles)"],
        "llk_push_tiles": [f"window_close<{WRITE}>(operand, num_tiles)"],
    },
    "llk_unpack_A_api.h": {
        "llk_unpack_A": [f"window_use<{READ}>(operand, tile_index)"],
        "llk_unpack_A_block": [
            f"window_cover<{READ}>(operand, start_tile_index + ntiles)"
        ],
    },
    "llk_unpack_AB_api.h": {
        "llk_unpack_AB": [
            f"window_use<{READ}>(operandA, tile_index_a)",
            f"window_use<{READ}>(operandB, tile_index_b)",
        ]
    },
    "llk_unpack_AB_reduce_api.h": {
        "llk_unpack_AB_reduce": [
            f"window_use<{READ}>(operandA, tile_index_a)",
            f"window_use<{READ}>(operandB, tile_index_b)",
        ]
    },
    "llk_unpack_AB_matmul_api.h": {
        "llk_unpack_AB_matmul": [
            f"window_use<{READ}>(operandA, tile_index_a + (rt_dim - 1) * kt_dim)",
            f"window_use<{READ}>(operandB, tile_index_b + ct_dim - 1)",
        ]
    },
    "llk_unpack_reduce_api.h": {
        "llk_unpack_reduce": [f"window_use<{READ}>(operand, tile_index)"]
    },
    "llk_unpack_tilize_api.h": {
        "llk_unpack_tilize": [f"window_use<{READ}>(operand, 0)"],
        "llk_unpack_tilizeA_B": [
            f"window_use<{READ}>(operandA, 0)",
            f"window_use<{READ}>(operandB, tile_index_b)",
        ],
    },
    "llk_unpack_untilize_api.h": {
        "llk_unpack_untilize_pass": [f"window_use<{READ}>(operand, 0)"]
    },
    "llk_math_matmul.h": {
        "_llk_math_matmul_init_": [f"registers_load<{FPU_REPLAY}>()"],
        "_llk_math_matmul_": [f"registers_use<{FPU_REPLAY}>()"],
    },
    "llk_math_reduce.h": {
        "_llk_math_reduce_init_": [f"registers_load<{REDUCE_REPLAY}>()"],
        "_llk_math_reduce_": [f"registers_use<{REDUCE_REPLAY}>()"],
    },
    "llk_math_transpose_dest.h": {
        "_llk_math_transpose_dest_init_": [f"registers_load<{FPU_REPLAY}>()"],
        "_llk_math_transpose_dest_": [f"registers_use<{FPU_REPLAY}>()"],
    },
}
WORMHOLE_STATEMENTS = {
    "llk_unpack_tilize_api.h": {
        "llk_unpack_fast_tilize_block": [f"window_use<{READ}>(operand, 0)"]
    },
    "llk_pack_fast_tilize_api.h": {
        "llk_pack_fast_tilize_block": [
            f"window_use<{SECTION}>(0, tile_index)",
            f"window_cover<{WRITE}>(output, output_tile_index + unit_dim * num_units)",
        ]
    },
}
# A tile address is computed from one of these.
BUFFER_ADDRESS = re.compile(r"fifo_rd_ptr|fifo_wr_ptr|get_output_tile_address")
# Clang does not deduce a callable from the bare name of a function template. GCC takes
# its default arguments.
DEDUCTION_FIXES = {
    "gcd.h": ("calculate_sfpu_gcd,", "calculate_sfpu_gcd<>,"),
    "lcm.h": ("calculate_sfpu_lcm,", "calculate_sfpu_lcm<>,"),
}
UNPACK, UNARY = "Operand<Exu::Unpack>::", "OperationUnpackUnary::"
ON_UNPACKER_B = (
    "_llk_unpack_A_asserts_check_unpacker_B_<"
    "BType, acc_to_dest, binary_reuse_dest, unpack_to_dest>()"
)


def reconfigure_geometry(source):
    """The library programs the face geometry for FACE_ROW_MAJOR, but the published hook
    discards it."""
    end = f"""_dst_format[src{source.lower()}_operand_id]),
        StateDiscard<std::uint32_t>(tile_size),
        StateDiscard<std::uint32_t>(face_r_dim),
        StateDiscard<std::uint32_t>(num_faces)));"""
    return (
        end,
        end + f"""
    if constexpr (dim_stride_target == p_dim_stride_target::FACE_ROW_MAJOR) {{
        SAN_HOOK(reconfigure(
            StateVal<{UNPACK}FaceHeight{source}>(face_r_dim),
            StateVal<{UNPACK}NumFaces{source}>(num_faces)));
    }}""",
    )


def choose_unpacker(field):
    """A broadcast without accumulation reads its operand through unpacker B, but the
    published hook names A."""
    return (
        f"StateVal<{UNPACK}{field}A>",
        f"StateVal<std::conditional_t<{ON_UNPACKER_B}, "
        f"{UNPACK}{field}B, {UNPACK}{field}A>>",
    )


# Published hooks that report correct kernels, with the statement that matches what the
# library programs.
# The evidence for each is in working/A-sanitizer-audit.md, section 6.3. Entries are
# (published, repaired, occurrences).
REPAIRS = {
    "llk_unpack_common_api.h": [(*reconfigure_geometry(source), 1) for source in "AB"],
    "llk_unpack_A_api.h": [
        *(
            (*choose_unpacker(field), None)
            for field in ("InputFormat", "OutputFormat", "FaceHeight", "NumFaces")
        ),
        (
            "init<OperationUnpackUnary>(\n"
            f"        StateVal<{UNARY}BroadcastType>(to_underlying(BType)),\n"
            f"        StateVal<{UNARY}AccumulateToDest>(acc_to_dest)",
            "init<OperationUnpackUnary>(\n"
            f"        StateVal<{UNARY}BroadcastType>(to_underlying(BType)),\n"
            f"        StateVal<{UNARY}AccumulateToDest>(\n"
            "            acc_to_dest && "
            "(transpose_of_faces == 0 || within_face_16x16_transpose == 0))",
            1,
        ),
    ],
    "llk_math_unary_datacopy_api.h": [
        (
            "Datacopy::NumFaces>(get_operand_num_faces(operand_id)),\n"
            "        StateVal<Operand<Exu::Fpu>::Format>"
            "(unpack_dst_format[operand_id])",
            "Datacopy::NumFaces>(get_operand_num_faces(operand_id)),\n"
            "        std::conditional_t<src_b_bcast_type == BroadcastType::NONE, "
            "StateVal<Operand<Exu::Fpu>::Format>, "
            "StateDiscard<std::uint32_t>>(unpack_dst_format[operand_id])",
            None,
        ),
        (
            "StateVal<Operand<Exu::Fpu>::Format>(dst_format)",
            "std::conditional_t<src_b_bcast_type == BroadcastType::NONE, "
            "StateVal<Operand<Exu::Fpu>::Format>, "
            "StateDiscard<std::uint32_t>>(dst_format)",
            1,
        ),
    ],
}
BLACKHOLE_REPAIRS = {
    "llk_pack_common_api.h": [
        (
            "StateVal<Operand<Exu::Pack>::TileWidth>(tile_c_dim),\n"
            "        StateVal<Operand<Exu::Pack>::NumFaces>(num_faces),"
            "\n        StateVal<Operand<Exu::Pack>::PartialFace>(false)",
            "StateVal<Operand<Exu::Pack>::TileWidth>(tile_c_dim),\n"
            "        StateVal<Operand<Exu::Pack>::NumFaces>(num_faces),"
            "\n        StateVal<Operand<Exu::Pack>::FaceHeight>"
            "(get_output_face_r_dim(output_id)),"
            "\n        StateVal<Operand<Exu::Pack>::PartialFace>(false)",
            None,
        )
    ]
}
# LLK headers find the library's assertion header next to themselves. The static side
# needs its own definition there, too.
ASSERTIONS = Path(__file__).resolve().parent / "lowering/llk_assert.h"
ARCHITECTURES = {"wormhole": "wormhole_b0", "blackhole": "blackhole"}
KNOWN = {
    "get_dest_max_tiles",
    "Dst",
    "DST_SYNC_MODE",
    "DST_ACCUM_MODE",
    "DstTileShape",
    "Tile32x32",
    "out_of_order_output",
    "block_ct_dim",
    "tile_dst_ct_offset",
}


def closing(text, start, opening, ending):
    depth = 0
    for index in range(start, len(text)):
        depth += (text[index] == opening) - (text[index] == ending)
        if depth == 0:
            return index
    raise ValueError("unbalanced parentheses")


def operands(statement):
    arguments = statement[statement.index("(") + 1 : -1]
    return {name for name in re.findall(r"[A-Za-z_]\w*", arguments)} - KNOWN


def annotate(text, function, statements):
    count, position = 0, 0
    pattern = re.compile(rf"\binline\b[^;{{}}()]*\bvoid {re.escape(function)}\(")
    while match := pattern.search(text, position):
        end = closing(text, match.end() - 1, "(", ")")
        parameters = set(re.findall(r"[A-Za-z_]\w*", text[match.end() : end]))
        body = text.index("{", end) + 1
        position = body
        for statement in statements:
            missing = operands(statement) - parameters
            if missing:
                raise SystemExit(
                    f"{function}: parameter {sorted(missing)} no longer exists"
                )
        inserted = "".join(f"\n    SAN_HOOK({statement});" for statement in statements)
        text = text[:body] + inserted + text[body:]
        position = body + len(inserted)
        count += 1
    if count == 0:
        raise SystemExit(f"{function}: no definition found")
    return text, count


def template_parameters(text, name):
    """Return the template parameter names of each definition of an API function."""
    declaration = re.compile(
        rf"(?:template\s*<([^{{}};]*?)>\s*)?\bALWI\s+void\s+{re.escape(name)}\("
    )
    return [
        (
            set(re.findall(r"(\w+)\s*(?==|,|$)", re.sub(r"=[^,]*", "", match.group(1))))
            if match.group(1)
            else set()
        )
        for match in declaration.finditer(text)
    ]


def shared_parameters(texts, contracts):
    """Map each owner to the template parameters that all functions of it have.

    An init and an execute with different values of such a parameter are different
    instances of the operation, so what one loads is not what the other needs.
    """
    shared = {FPU_OWNER: set()}
    for name, contract in contracts.items():
        for text in texts:
            for parameters in template_parameters(text, name):
                owner = contract["owner"]
                shared[owner] = shared.get(owner, parameters) & parameters
    return shared


def attach_contracts(text, contracts, shared, attached):
    """Declare the contract of each listed function at the start of its body."""
    names = "|".join(sorted(map(re.escape, contracts), key=len, reverse=True))
    pattern, position = re.compile(rf"\bALWI\s+void\s+({names})\("), 0
    while match := pattern.search(text, position):
        end = closing(text, match.end() - 1, "(", ")")
        position = end
        if not text[end + 1 :].lstrip().startswith("{"):
            continue
        body = text.index("{", end) + 1
        contract = contracts[match.group(1)]
        parameters = sorted(shared[contract["owner"]])
        owner = f"ttc::Instance({', '.join([str(contract['owner']), *parameters])})"
        masks = f"{owner}, {contract['uses']}, {contract['loads']}"
        values = f"{masks}, ttc::CalleeHooks::{contract['hooks']}"
        inserted = f"\n    MATH(LLK_CONTRACT({values});)"
        text = text[:body] + inserted + text[body:]
        position = body + len(inserted)
        attached[match.group(1)] += 1
    return text


class Overlay:
    """Edited copies of installed headers. The installed files stay as they are."""

    def __init__(self, directory):
        self.directory = directory
        self.texts = {}

    def read(self, source):
        return self.texts.get(source) or source.read_text()

    def write(self, source, text):
        if '"sanitizer/api.h"' not in text:
            text = text.replace(
                "#pragma once\n", '#pragma once\n#include "sanitizer/api.h"\n', 1
            )
        self.texts[source] = text

    def save(self):
        lines = []
        for source, text in self.texts.items():
            target = self.directory / source.relative_to(source.parents[2])
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(text)
            lines.append(f"{source.resolve()}\t{target.resolve()}\n")
        (self.directory / "overlay.tsv").write_text("".join(lines))


def unchecked_functions(ckernels, overlay):
    """List the LLK API functions that address a buffer without a window contract."""
    found = set()
    for source in sorted((ckernels / "llk_api").rglob("*.h")):
        text = overlay.read(source)
        for match in re.finditer(r"\binline\b[^;{}()]*\bvoid (\w+)\(", text):
            body = text.find("{", closing(text, match.end() - 1, "(", ")"))
            content = text[body : closing(text, body, "{", "}")]
            if BUFFER_ADDRESS.search(content) and "SAN_HOOK(window_" not in content:
                found.add(match.group(1))
    return sorted(found)


def repair(text, header, repairs):
    for published, repaired, occurrences in repairs:
        found = text.count(published)
        if found == 0 or (occurrences is not None and found != occurrences):
            raise SystemExit(
                f"{header}: expected {occurrences or 'some'} uses of {published!r}, "
                f"found {found}"
            )
        text = text.replace(published, repaired)
    return text


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("metal", type=Path)
    parser.add_argument("architecture", choices=ARCHITECTURES)
    parser.add_argument("out", type=Path)
    parser.add_argument("contracts", type=Path, nargs="?")
    parser.add_argument("--as-published", action="store_true")
    args = parser.parse_args()
    directory = ARCHITECTURES[args.architecture]
    ckernels = args.metal / "tt_metal/hw/ckernels" / directory / "metal"
    api = args.metal / "tt_metal/hw/inc/api/compute"
    search = [
        ckernels / "llk_api",
        ckernels / "llk_io",
        args.metal / f"tt_metal/tt-llk/tt_llk_{directory}/llk_lib",
    ]
    overlay = Overlay(args.out)

    def locate(header):
        source = next(
            (path / header for path in search if (path / header).is_file()), None
        )
        if source is None:
            raise SystemExit(f"{header}: not found for {args.architecture}")
        return source

    if not args.as_published:
        repairs = REPAIRS | (
            BLACKHOLE_REPAIRS if args.architecture == "blackhole" else {}
        )
        for header, changes in repairs.items():
            overlay.write(
                locate(header), repair(overlay.read(locate(header)), header, changes)
            )
    total = 0
    tables = [STATEMENTS]
    if args.architecture == "wormhole":
        tables.append(WORMHOLE_STATEMENTS)
    for header, functions in (row for table in tables for row in table.items()):
        text = overlay.read(locate(header))
        for function, statements in functions.items():
            text, count = annotate(text, function, statements)
            total += count * len(statements)
        overlay.write(locate(header), text)
    for header, (bare, explicit) in DEDUCTION_FIXES.items():
        overlay.write(
            api / header,
            repair(overlay.read(api / header), header, [(bare, explicit, 1)]),
        )
    attached = collections.Counter()
    if args.contracts:
        contracts = json.loads(args.contracts.read_text())["contracts"]
        sources = sorted(api.rglob("*.h"))
        shared = shared_parameters(
            [overlay.read(source) for source in sources], contracts
        )
        for source in sources:
            text = attach_contracts(overlay.read(source), contracts, shared, attached)
            if text != overlay.read(source):
                overlay.write(source, text)
        missing = sorted(set(contracts) - set(attached))
        if missing:
            raise SystemExit(f"no definition found for {missing}")
    assertions = args.metal / "tt_metal/tt-llk/common" / ASSERTIONS.name
    overlay.texts[assertions] = f'#pragma once\n#include "{ASSERTIONS}"\n'
    overlay.save()
    print("no window contract:", ", ".join(unchecked_functions(ckernels, overlay)))
    print(
        f"{args.architecture}: {len(overlay.texts)} headers, {total} statements "
        f"and {sum(attached.values())} contracts attached"
    )


if __name__ == "__main__":
    main()
