#!/usr/bin/env python3
"""Collect the state each LLK init, uninit, reconfigure and configure function wrote in
the
traced corpus.

usage: footprints.py OUT.json [--jobs N]
A write belongs to every such function on its call stack, so a wrapper repeats the
writes of what it calls. One row is one (architecture, thread, function, kind, register,
mask). Only functions that wrote something appear."""

import argparse
import collections
import concurrent.futures
import json
import pathlib
import re

from attribute import attribute

CORPUS = pathlib.Path("/home/user/ttkl-env/corpus")
DEFINES = "/home/user/ttkl-env/tt-metal/tt_metal/hw/inc/internal/tt-1xx/"
HEADERS = {
    "wh": DEFINES + "wormhole/wormhole_b0_defines/cfg_defines.h",
    "bh": DEFINES + "blackhole/cfg_defines.h",
}
FUNCTION = re.compile(r"(?:^|[\s:])(_?llk_\w+)\s*(<.*>)?\(")
SELECTED = re.compile(r"init|reconfig|configure")
KINDS = {"CFG", "THD", "MOP", "MPZ", "RPL", "SFC", "SMI", "ADC", "RWC"}
SECTION = re.compile(r"^// Registers for (\w+)")
DEFINE = re.compile(r"^#define (\w+)_(ADDR32|SHAMT|MASK) (0x[0-9a-fA-F]+|\d+)\s*$")
MAX_VALUES = 8


def register_fields(arch):
    """Return {is_thread_register: {address: [(mask, name)]}}."""
    parts, section = collections.defaultdict(dict), None
    for line in open(HEADERS[arch], encoding="utf-8"):
        if match := SECTION.match(line):
            section = match.group(1)
        elif match := DEFINE.match(line):
            parts[section == "THREAD", match.group(1)][match.group(2)] = int(
                match.group(3), 0
            )
    table = {True: collections.defaultdict(list), False: collections.defaultdict(list)}
    for (is_thread, name), part in parts.items():
        if len(part) == 3:
            table[is_thread][part["ADDR32"]].append((part["MASK"], name))
    return table


def functions_of(stack):
    names = {}
    for signature, _, _ in stack:
        if (match := FUNCTION.search(signature)) and SELECTED.search(match.group(1)):
            names.setdefault(match.group(1), match.group(2) or "")
    return names


def collect(path):
    rows, runs = {}, []
    seen = set()
    for record, run, stack in attribute(
        str(path), str(path.with_suffix(".cache")), KINDS
    ):
        if run["elf"] not in seen:
            seen.add(run["elf"])
            runs.append((run["matched_words"], run["words"]))
        for name, template in functions_of(stack).items():
            key = (run["thread"], name, record["kind"], record["reg"], record["mask"])
            row = rows.setdefault(
                key, {"count": 0, "changed": 0, "values": set(), "templates": set()}
            )
            row["count"] += 1
            row["changed"] |= (record["old"] ^ record["new"]) & (record["mask"] or 0)
            row["values"].add(
                record["new"] & record["mask"] if record["mask"] else record["new"]
            )
            row["templates"].add(template)
    return path.stem, rows, runs


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out")
    parser.add_argument("--jobs", type=int, default=24)
    options = parser.parse_args()
    output = []
    for arch in ("wh", "bh"):
        fields = register_fields(arch)
        merged, runs = {}, []
        traces = sorted((CORPUS / arch).glob("*.trace"))
        with concurrent.futures.ProcessPoolExecutor(options.jobs) as pool:
            for program, rows, program_runs in pool.map(collect, traces):
                runs += program_runs
                for key, row in rows.items():
                    total = merged.setdefault(
                        key,
                        {
                            "count": 0,
                            "changed": 0,
                            "values": set(),
                            "templates": set(),
                            "programs": 0,
                        },
                    )
                    total["programs"] += 1
                    total["count"] += row["count"]
                    total["changed"] |= row["changed"]
                    total["values"] |= row["values"]
                    total["templates"] |= row["templates"]
        for (thread, name, kind, register, mask), row in sorted(merged.items()):
            named = [
                field
                for bits, field in fields[kind == "THD"].get(register, [])
                if bits & mask
            ]
            output.append(
                {
                    "arch": arch,
                    "thread": ("unpack", "math", "pack")[thread],
                    "function": name,
                    "kind": kind,
                    "register": register,
                    "mask": f"{mask:#x}",
                    "changed_bits": f"{row['changed']:#x}",
                    "fields": named if kind in ("CFG", "THD") else [],
                    "values": [
                        f"{value:#x}" for value in sorted(row["values"])[:MAX_VALUES]
                    ],
                    "distinct_values": len(row["values"]),
                    "templates": len(row["templates"]),
                    "count": row["count"],
                    "programs": row["programs"],
                }
            )
        full = sum(matched == total for matched, total in runs)
        print(
            f"{arch}: {len(traces)} traces, {len(runs)} kernel ELFs, "
            f"{full} with every recorded word matched, "
            f"{len({key[1] for key in merged})} functions, {len(merged)} rows"
        )
    with open(options.out, "w", encoding="utf-8") as out:
        out.write("[\n" + ",\n".join(json.dumps(row) for row in output) + "\n]\n")


if __name__ == "__main__":
    main()
