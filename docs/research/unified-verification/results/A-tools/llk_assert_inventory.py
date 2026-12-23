#!/usr/bin/env python3
"""List every LLK_ASSERT in the Wormhole and Blackhole LLK sources and classify what it
protects.

Classification is by keywords in the condition and message, first match wins, in the
order of RULES. It is a reading aid: the condition and message are kept in the output so
that a class can be checked.

Usage: llk_assert_inventory.py --metal DIR --out JSON
"""

import argparse
import collections
import json
import re
from pathlib import Path

SCOPES = {
    "wormhole_llk_lib": ("tt_metal/tt-llk/tt_llk_wormhole_b0",),
    "blackhole_llk_lib": ("tt_metal/tt-llk/tt_llk_blackhole",),
    "shared_llk": ("tt_metal/tt-llk/common",),
    "wormhole_llk_api": ("tt_metal/hw/ckernels/wormhole_b0/metal",),
    "blackhole_llk_api": ("tt_metal/hw/ckernels/blackhole/metal",),
    "compute_api": ("tt_metal/hw/inc/api/compute",),
}
RULES = [
    (
        "circular_buffer_or_l1_bounds",
        r"cb_access_within_bounds|fifo_|CB boundary|valid_L1_address",
    ),
    (
        "configured_state_readback",
        r"configured_correctly|mismatch\. Uncomment|DEVICE_PRINT #|MATCHES|_actual|"
        r"== *actual|zero_flag|fp32_dest_acc_en ==|guard",
    ),
    (
        "destination_bounds",
        r"get_dest_max_tiles|dst_index|dst_tile|dest_index|dest_tile|DEST_|exceeds? "
        r".*dest|tile_index_dst|dst_idx|idst|odst|max_dst|dest bank|half dest",
    ),
    (
        "tile_geometry",
        r"num_faces|face_r_dim|face_c_dim|tile_[rc]_dim|tensor_shape|partial_face|"
        r"narrow|unpA_|unpB_|tile dim|r_dim|c_dim|row_num|face",
    ),
    ("data_format", r"format|Format|int32|Int32|uint|Float|bfp|Bfp|fp32|is_32bit"),
    (
        "mop_replay_or_counter_range",
        r"replay|mop|MOP|iteration|loop|num_rows|block_|ct_dim|rt_dim|kt_dim|"
        r"num_tiles|count|stride|addr",
    ),
    ("synchronization", r"semaphore|sem_|mutex|dvalid|context|sync|wait"),
    (
        "other_range_or_encoding",
        r"unit_dim|rank_|total_pacrs|Mask|max_value|GprCount|0x3u|valid_scores|"
        r"overlaps|state_id|score_half|out of range",
    ),
    (
        "mode_or_option",
        r"mode|Mode|type|Type|reuse|bcast|broadcast|BroadcastType|fidelity|approx|"
        r"enable|supported|unsupported|not support",
    ),
]


def arguments(text, start):
    """Return the balanced text inside the parentheses that open at start."""
    depth, index, quoted = 0, start, False
    while True:
        char = text[index]
        if char == '"' and text[index - 1] != "\\":
            quoted = not quoted
        elif not quoted:
            depth += {"(": 1, ")": -1}.get(char, 0)
            if depth == 0:
                return text[start + 1 : index]
        index += 1


def split_condition(body):
    """Separate the condition from the message, which is the last string literal
    argument."""
    literal = body.find('"')
    if literal < 0:
        return " ".join(body.split()), ""
    condition = " ".join(body[:literal].rstrip().rstrip(",").split())
    message = "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', body[literal:]))
    return condition, message


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--metal", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    report = {"rules": [name for name, _ in RULES] + ["other"], "scopes": {}}
    for scope, roots in SCOPES.items():
        entries = []
        for root in roots:
            for path in sorted((args.metal / root).rglob("*.h")):
                text = re.sub(
                    r"//[^\n]*|/\*.*?\*/",
                    lambda match: re.sub(r"[^\n]", " ", match.group()),
                    path.read_text(),
                    flags=re.S,
                )
                for match in re.finditer(
                    r"\b(LLK_ASSERT|LLK_PANIC|LLK_VALIDATE_TENSOR_SHAPE_\w+)\s*\(", text
                ):
                    if (
                        text[text.rfind("\n", 0, match.start()) + 1 :]
                        .lstrip()
                        .startswith("#")
                    ):
                        continue
                    macro, (condition, message) = match.group(1), split_condition(
                        arguments(text, match.end() - 1)
                    )
                    subject = f"{condition} {message}"
                    kind = (
                        "tensor_shape_coverage"
                        if macro.startswith("LLK_VALIDATE")
                        else next(
                            (
                                name
                                for name, pattern in RULES
                                if re.search(pattern, subject)
                            ),
                            "other",
                        )
                    )
                    entries.append(
                        {
                            "file": str(path.relative_to(args.metal)),
                            "line": text.count("\n", 0, match.start()) + 1,
                            "macro": macro,
                            "class": kind,
                            "condition": condition[:300],
                            "message": message[:200],
                        }
                    )
        report["scopes"][scope] = {
            "total": len(entries),
            "by_class": dict(
                collections.Counter(e["class"] for e in entries).most_common()
            ),
            "entries": entries,
        }
        print(f"{scope:20s} {len(entries):4d} {report['scopes'][scope]['by_class']}")
    args.out.write_text(json.dumps(report, indent=1) + "\n")


if __name__ == "__main__":
    main()
