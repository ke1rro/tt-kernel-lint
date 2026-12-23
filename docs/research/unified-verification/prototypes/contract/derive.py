"""Derive the SFPU contracts of the compute API from the extracted footprints.

usage: derive.py FOOTPRINT.json {wh,bh} OUT.json

FOOTPRINT.json is the output of constants.py. An operation gets a contract when one of
its functions was analyzed:
  uses       shared registers that the function reads and does not write, as a mask over
    kSharedRegisters
  loads      shared registers that the function writes
  hooks      kPreserveUnits if every other write of the function is outside the state
    that FPU operations rely on,
             kForgetUnits if not, kApply for an FPU operation, whose LLK hooks describe
             the rest of its effect
  unordered  shared registers that the function both reads and writes. A use before the
    write is not checked.
The evidence is one corpus. A function that the corpus does not contain gets no contract
and stays an unknown effect.
"""

import json
import re
import sys
from pathlib import Path

ENVIRONMENT = Path("/home/user/ttkl-env")
DEFINES = {"wh": "wormhole/wormhole_b0_defines", "bh": "blackhole"}
FIRST_CONSTANT = 12
REPLAY_SLOTS, REPLAY_CELL, FIRST_REPLAY_BIT = 32, 8, 3
FPU_OWNER = 0xFFFE
SFPU_STATE = re.compile(
    r"ADDR_MOD_(AB|DST|BIAS)_SEC[67]_|ADDR_MOD_SET_Base|"
    r"DEST_TARGET_REG_CFG_MATH_Offset|PRNG_SEED_"
)
DEST_OFFSET_WRITER = "set_dst_write_addr"


def register_names(target):
    text = (
        ENVIRONMENT
        / "tt-metal/tt_metal/hw/inc/internal/tt-1xx"
        / DEFINES[target]
        / "cfg_defines.h"
    ).read_text()
    names, space = {}, "config"
    for line in text.splitlines():
        if section := re.match(r"// Registers for (\w+)", line):
            space = "thread-config" if section.group(1) == "THREAD" else "config"
        elif match := re.match(r"#define (\w+)_ADDR32 (\d+)", line):
            names.setdefault((space, int(match.group(2))), []).append(match.group(1))
    return names


def foreign(accesses, unresolved, names):
    """Return the writes that may touch state outside the SFPU part."""
    found = []
    for space, address, length, _ in accesses:
        if space in ("sfpu-config", "sfpu-constant-read", "replay-read"):
            continue
        if space == "replay" and None not in (address, length):
            continue
        if space in ("config", "thread-config") and address is not None:
            registers = names.get((space, address), [f"{space}[{address}]"])
            if all(SFPU_STATE.match(register) for register in registers):
                continue
            found.append(registers[0])
        elif space == "unresolved":
            found += [site for site in unresolved if DEST_OFFSET_WRITER not in site]
        else:
            found.append(f"{space}[{address}+{length}]")
    return sorted(set(found))


def mask(addresses):
    return sum(
        1 << (int(address) - FIRST_CONSTANT)
        for address in addresses
        if FIRST_CONSTANT <= int(address) <= 14
    )


def replay_mask(accesses, kind):
    cells = set()
    for space, address, length, _ in accesses:
        if space == kind and None not in (address, length):
            cells |= {
                slot // REPLAY_CELL
                for slot in range(address, address + (length or REPLAY_SLOTS))
            }
    return sum(1 << (FIRST_REPLAY_BIT + cell) for cell in cells)


def main():
    source, target, out = Path(sys.argv[1]), sys.argv[2], Path(sys.argv[3])
    data = json.loads(source.read_text())
    names = register_names(target)
    contracts = {}
    owners = sorted({name.removesuffix("_init") for name in data["functions"]})
    for name, accesses in data["accesses"].items():
        function = data["functions"].get(name, {})
        operation = name.removesuffix("_init")
        recorded = replay_mask(accesses, "replay")
        if operation not in owners:
            if recorded:
                contracts[name] = {
                    "owner": FPU_OWNER,
                    "uses": 0,
                    "loads": recorded,
                    "hooks": "kApply",
                }
            continue
        reads = mask(function.get("reads", ())) | replay_mask(accesses, "replay-read")
        writes = mask(function.get("writes", ())) | recorded
        others = foreign(accesses, data["unresolved"].get(name, ()), names)
        contracts[name] = {
            "owner": owners.index(operation) + 1,
            "uses": reads & ~writes,
            "loads": writes,
            "hooks": "kForgetUnits" if others else "kPreserveUnits",
        }
        if reads & writes:
            contracts[name]["unordered"] = reads & writes
        if others:
            contracts[name]["changes"] = others
    loaded = {}
    for name, contract in contracts.items():
        loaded[contract["owner"]] = loaded.get(contract["owner"], 0) | contract["loads"]
    unmatched = sorted(
        name for name, c in contracts.items() if c["uses"] & ~loaded[c["owner"]]
    )
    out.write_text(
        json.dumps(
            {
                "target": target,
                "contexts": data["contexts"],
                "read_but_never_loaded": unmatched,
                "contracts": contracts,
            },
            indent=1,
        )
        + "\n"
    )
    print(
        target,
        len(contracts),
        "contracts,",
        sum(c["hooks"] == "kForgetUnits" for c in contracts.values()),
        "may change FPU state,",
        "loads during execution:",
        [n for n, c in contracts.items() if c["loads"] and not n.endswith("_init")],
        "unmatched reads:",
        unmatched,
        "unordered:",
        {n: c["unordered"] for n, c in contracts.items() if "unordered" in c},
    )


if __name__ == "__main__":
    main()
