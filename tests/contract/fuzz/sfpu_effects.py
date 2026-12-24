#!/usr/bin/env python3
"""Measure which shared registers each SFPU operation loads, needs and overwrites.

usage: sfpu_effects.py --out sfpu_effects.json [--jobs N] [--metal DIR] [--sfpi DIR]

Every pair NAME_tile_init, NAME_tile of the compute API is compiled with SFPI GCC and
interpreted (device_code.py). The table is evidence for the oracle of the fuzzer. It is
not read by tt-contract-check, and must not be derived from its contracts.

The output has "calls", which maps an operation to its header, init statement and
statement, and ARCH-MACROS (macros are on or off), which maps it to the registers and
values that

  init    its init writes
  needs   it reads before it writes them
  uses    it writes
  recorded  replay slots, as "FIRST-LAST", that the compiler records by itself for the
          operation. It avoids slots that the same function records explicitly, and only
          those. The other entries are measured without this optimization.

A replay slot is "slotN" with an instruction as value, a data register is "dataN" with
the value "kept". A data register in "needs" holds a result of the init or of an earlier
call. The value is "startup" if nothing
has written the register, and "?" if it depends on an argument. Operations that do not
compile for an architecture are missing.
"""

import argparse
import concurrent.futures
import json
import os
import re
import sys
import tempfile
from pathlib import Path

import device_code
from device_code import mark

API = "tt_metal/hw/inc/api/compute"
HEADERS = (
    "compute_kernel_api.h",
    "binary_max_min.h",
    "eltwise_binary_sfpu.h",
    "logsigmoid.h",
    "xlogy.h",
    "cumsum.h",
)
FUNCTION = re.compile(
    r"(?:template\s*<([^;{]*?)>\s*)?(?:\[\[[^\]]*\]\]\s*)?ALWI void (\w+)\s*\(([^)]*)\)"
)
COMMENT = re.compile(r"/\*.*?\*/|//[^\n]*", re.DOTALL)
TYPES = {"uint32_t IN_DTYPE": "5", "uint32_t OUT_DTYPE": "5"}
TYPES |= {"bool APPROXIMATION_MODE": "false"}
ONE = "0x3f800000u"


def split(parameters):
    parts = [" ".join(part.split()) for part in parameters.split(",")]
    return [part for part in parts if part and "=" not in part]


def template_argument(name, parameter):
    if parameter.startswith("DataFormat"):
        integer = name.startswith(("bitwise", "left_shift", "right_shift"))
        return f"DataFormat::{'Int32' if integer else 'Float16_b'}"
    return TYPES[parameter]


def value_arguments(name, parameters):
    tiles = 0
    number = "2u" if name.startswith("power") else ONE
    for parameter in split(parameters):
        if "dst" in parameter:
            yield str(0 if parameter.split()[-1].startswith("odst") else tiles)
            tiles += 1
        else:
            yield "1.0f" if parameter.startswith("float") else number


def call(name, signature):
    types, parameters = signature
    chosen = ", ".join(template_argument(name, part) for part in split(types))
    arguments = ", ".join(value_arguments(name, parameters))
    return f"{name}{f'<{chosen}>' if chosen else ''}({arguments});"


def list_operations(metal):
    """Yield (name, header, init statement, statement) for the SFPU operations."""
    root = Path(metal) / API
    for path in [*sorted(root.glob("eltwise_unary/*.h")), *(root / h for h in HEADERS)]:
        found = {}
        for match in FUNCTION.finditer(COMMENT.sub("", path.read_text())):
            found.setdefault(match[2], (match[1] or "", match[3]))
        for name, signature in found.items():
            init = f"{name}_init"
            if name.endswith("_tile") and init in found:
                header = str(path.relative_to(root.parents[1]))
                yield name, header, call(init, found[init]), call(name, signature)


def kernel(header, init, use):
    """Return a kernel that copies three tiles to Dst and runs the operation once."""
    return f"""#include "api/compute/common.h"
#include "api/compute/compute_kernel_api.h"
#include "api/compute/tile_move_copy.h"
#include "{header}"
void kernel_main() {{
    compute_kernel_hw_startup(0, 0, 16);
    copy_init(0);
    tile_regs_acquire();
    {mark(1)}
    {init}
    {mark(2)}
    {use}
    {mark(3)}
    tile_regs_commit();
    tile_regs_wait();
    tile_regs_release();
}}
"""


def effects(trace):
    """Return needs, init and uses of a traced kernel."""
    parts = {
        "init": (trace.sfpu_writes.get(1, {}), trace.replay_writes.get(1, {})),
        "needs": (trace.sfpu_reads.get(2, {}), trace.replay_reads.get(2, {})),
        "uses": (trace.sfpu_writes.get(2, {}), trace.replay_writes.get(2, {})),
    }
    found = {
        part: registers | {f"slot{number}": word for number, word in slots.items()}
        for part, (registers, slots) in parts.items()
    }
    writes, reads = trace.data_writes, trace.data_reads
    data = writes.get(1, ()), reads.get(2, ()), writes.get(2, ())
    for registers, numbers in zip(found.values(), data):
        registers |= {f"data{number}": "kept" for number in sorted(numbers)}
    for registers in found.values():
        registers.pop("lanes", None)
    return {part: registers for part, registers in found.items() if registers}


def measure(job, args, work):
    (arch, macros), (name, header, init, use) = job
    context = arch, kernel(header, init, use), "math", args.metal, args.sfpi, macros
    try:
        explicit, complete = (
            device_code.run_kernel(*context, work, explicit_replay=value)
            for value in (True, False)
        )
    except device_code.CompileError:
        return None
    found = effects(explicit)
    slots = complete.replay_writes.get(2, {}).keys()
    slots -= explicit.replay_writes.get(2, {}).keys()
    if slots:
        found["recorded"] = f"{min(slots)}-{max(slots)}"
    return found


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=min(16, os.cpu_count() or 1))
    parser.add_argument("--metal", type=Path, default=os.getenv("TTKL_TT_METAL_ROOT"))
    parser.add_argument("--sfpi", type=Path, default=os.getenv("TTKL_SFPI_ROOT"))
    args = parser.parse_args()
    if args.metal is None or args.sfpi is None:
        parser.error("use --metal and --sfpi, or set the variables of README.md")
    operations = list(list_operations(args.metal))
    jobs = [
        ((arch, macros), operation)
        for arch in ("wh", "bh")
        for macros in (False, True)
        for operation in operations
    ]
    with tempfile.TemporaryDirectory() as work:
        with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
            rows = list(pool.map(lambda job: measure(job, args, work), jobs))
    table = {"calls": {name: call for name, *call in operations}}
    for ((arch, macros), (name, *_)), row in zip(jobs, rows):
        if row is not None:
            table.setdefault(f"{arch}-{'on' if macros else 'off'}", {})[name] = row
    lines = (
        f" {json.dumps(key)}: {{\n"
        + ",\n".join(f"  {json.dumps(k)}: {json.dumps(v)}" for k, v in part.items())
        + "\n }"
        for key, part in table.items()
    )
    args.out.write_text("{\n" + ",\n".join(lines) + "\n}\n")


if __name__ == "__main__":
    sys.exit(main())
