"""Run uvc on compute kernels that break the hardware protocol in ways that the hooks
may not state.

usage: r_kernels.py [--uvc PATH] [--prototype DIR] [--out FILE]

Each kernel breaks the listed clause on the listed thread, except those that are
right. A kernel is missed when that thread has no violated and no undecided site of
that clause.
"""

import argparse
import importlib.util
import json
import os
import subprocess
import tempfile
from pathlib import Path

from r_build import PROTOTYPE

ROOT = Path(__file__).resolve().parents[5]
ENVIRONMENT = Path("/home/user/ttkl-env")
SFPI = ENVIRONMENT / "sfpi-7.90.0/sfpi"
HEADERS = ("matmul", "eltwise_binary_sfpu", "eltwise_unary/exp", "tilize")
HEAD = "\n".join(
    [
        "#include <cstdint>",
        '#include "api/compute/common.h"',
        '#include "api/compute/tile_move_copy.h"',
        '#include "api/compute/eltwise_binary.h"',
        '#include "api/compute/compute_kernel_api.h"',
        *(f'#include "api/compute/{name}.h"' for name in HEADERS),
        "constexpr auto a = tt::CBIndex::c_0;",
        "constexpr auto b = tt::CBIndex::c_1;",
        "constexpr auto out = tt::CBIndex::c_16;",
    ]
)
FAST_INIT = "exp_tile_init<true, 0x3F800000, InputClamping::None>();"


def kernel(init, waits, math, tiles):
    return f"""{HEAD}
void kernel_main() {{
    compute_kernel_hw_startup(a, b, out);
    {init}
    cb_wait_front(a, {waits[0]});
    cb_wait_front(b, {waits[1]});
    tile_regs_acquire();
    {math}
    tile_regs_commit();
    tile_regs_wait();
    cb_reserve_back(out, {tiles});
    for (uint32_t tile = 0; tile < {tiles}; ++tile) {{
        pack_tile(tile, out);
    }}
    cb_push_back(out, {tiles});
    cb_pop_front(a, {waits[0]});
    cb_pop_front(b, {waits[1]});
    tile_regs_release();
}}
"""


def block(waits, dst=0, dims="2, 2, 2"):
    return kernel(
        f"matmul_block_init(a, b, 0, {dims});",
        waits,
        f"matmul_block(a, b, 0, 0, {dst}, 0, {dims});",
        1,
    )


def sfpu(math, init="add_binary_tile_init();"):
    copies = "copy_tile_init(a); copy_tile(a, 0, 0); copy_tile(a, 0, 1);"
    return kernel("", (1, 1), f"{copies} {init} {math}", 1)


KERNELS = {
    "matmul_block_right": ("", "", block((4, 4))),
    "matmul_block_waits_for_one_tile": ("unpack", "window", block((1, 1))),
    "matmul_block_past_section": ("math", "window", block((4, 4), dst=6)),
    "binary_sfpu_right": ("", "", sfpu("add_binary_tile(0, 1, 0);")),
    "binary_sfpu_operand_past_section": (
        "math",
        "window",
        sfpu("add_binary_tile(0, 9, 0);"),
    ),
    "binary_sfpu_output_past_section": (
        "math",
        "window",
        sfpu("add_binary_tile(0, 1, 9);"),
    ),
    "unary_sfpu_past_section": (
        "math",
        "window",
        sfpu("exp_tile(9);", "exp_tile_init();"),
    ),
    "exp_exact_after_fast_init": (
        "math",
        "owner",
        sfpu("exp_tile(0);", FAST_INIT),
    ),
    "exp_without_init": ("math", "owner", sfpu("exp_tile(0);", "")),
    "tilize_waits_for_one_tile": (
        "unpack",
        "window",
        f"""{HEAD}
void kernel_main() {{
    compute_kernel_hw_startup(a, out);
    tilize_init(a, 4, out);
    cb_wait_front(a, 1);
    cb_reserve_back(out, 4);
    tilize_block(a, 4, out);
    cb_push_back(out, 4);
    cb_pop_front(a, 1);
    tilize_uninit(a, out);
}}
""",
    ),
}


def load(path):
    spec = importlib.util.spec_from_file_location(path.stem, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def sites(result, verdict):
    return sorted(
        {
            f"{site['clause']}:{site['slot']}"
            for site in result["sites"]
            if site["verdict"].startswith(verdict)
        }
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--uvc", type=Path, default=ENVIRONMENT / "uv-build/uvc")
    parser.add_argument("--prototype", type=Path, default=PROTOTYPE)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    os.environ["TTKL_SFPI_ROOT"] = str(SFPI)
    probe, results = load(ROOT / "docs/probe.py"), {}
    command = [args.uvc, f"--overlay={ENVIRONMENT / 'overlay/wormhole/overlay.tsv'}"]
    command += [f"-I{args.prototype / name}" for name in ("lowering", "include")]
    with tempfile.TemporaryDirectory(dir=ENVIRONMENT / "tmp/review") as directory:
        for name, (thread, clause, text) in KERNELS.items():
            log = probe.fixture(ROOT, Path(directory) / name, text)
            row = {"wrong_thread": thread, "clause": clause}
            for role in ("unpack", "math", "pack"):
                child = subprocess.run(
                    [*command, "--role", role, "--jit-log", log],
                    capture_output=True,
                    text=True,
                )
                if child.returncode != 0:
                    row[role] = {"error": child.stderr[-300:]}
                    continue
                result = json.loads(child.stdout)
                row[role] = {v: sites(result, v) for v in ("violated", "undecided")}
            found = sum(row[thread].values(), []) if thread else []
            row["missed"] = bool(thread) and not any(
                place.startswith(clause) for place in found
            )
            results[name] = row
            print(name, json.dumps(row))
    if args.out:
        args.out.write_text(json.dumps(results, indent=1) + "\n")


if __name__ == "__main__":
    main()
