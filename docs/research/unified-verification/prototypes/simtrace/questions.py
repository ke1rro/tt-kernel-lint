#!/usr/bin/env python3
"""Answer four questions about LLK footprints from the traced corpus.

usage: questions.py OUT.json
1. Does reduce_uninit write anything, and on which thread?
2. When does the single-operand unpack reconfigure write face geometry?
3. Do add, subtract and multiply inits write the same UNPACK state?
4. Which registers does a pack reconfigure write?
"""

import collections
import concurrent.futures
import json
import re
import sys

from attribute import attribute
from footprints import CORPUS, register_fields

KINDS = {"CFG", "THD", "MOP", "MPZ", "RPL", "ADC", "RWC", "SMI", "SFC"}
THREADS = ("unpack", "math", "pack")
RECONFIG = re.compile(r"_llk_unpack_reconfig_data_format_src([ab])_impl_<(.*)>\(")
OPERATION = re.compile(r"binary_tiles_init<.*?\(ckernel::EltwiseBinaryType\)(\d+)")
OPERATION_NAMES = {"0": "multiply", "1": "divide", "2": "add", "3": "subtract"}
GEOMETRY = {"wh": {53, 74, 92, 93}, "bh": {65, 86, 112, 113}}
FACE_MASKS = {92: 0xFFFF0000, 112: 0xFFFF0000}


def frames(stack):
    return [signature for signature, _, _ in stack]


def scan(path):
    arch = path.parent.name
    uninit = collections.Counter()
    reconfig = collections.defaultdict(collections.Counter)
    pack = collections.Counter()
    inits = collections.defaultdict(list)
    for record, run, stack in attribute(
        str(path), str(path.with_suffix(".cache")), KINDS
    ):
        names = frames(stack)
        text = "\n".join(names)
        thread = THREADS[run["thread"]]
        if "ckernel::reduce_uninit" in text:
            uninit[thread, record["kind"], record["reg"]] += 1
            uninit[thread, "math function", "llk_math_reduce_uninit" in text] += 1
        match = RECONFIG.search(text)
        if match and record["kind"] == "CFG":
            register = record["reg"]
            shape = register in GEOMETRY[arch] and (
                register not in FACE_MASKS or record["mask"] & FACE_MASKS[register]
            )
            reconfig["src" + match.group(1), match.group(2)][
                "geometry" if shape else "other"
            ] += 1
        if (
            "llk_pack_reconfig_data_format" in text
            and thread == "pack"
            and record["kind"] == "CFG"
        ):
            pack[record["reg"], record["mask"]] += 1
        match = OPERATION.search(text)
        if match and thread == "unpack" and "llk_unpack_AB_init<" in text:
            inits[
                run["elf"], OPERATION_NAMES.get(match.group(1), match.group(1))
            ].append((record["kind"], record["reg"], record["mask"], record["new"]))
    return arch, path.stem, uninit, reconfig, pack, inits


def main():
    traces = [
        path
        for arch in ("wh", "bh")
        for path in sorted((CORPUS / arch).glob("*.trace"))
    ]
    output = {
        arch: {
            "reduce_uninit": collections.Counter(),
            "reconfigure": {},
            "pack_reconfigure": collections.Counter(),
        }
        for arch in ("wh", "bh")
    }
    write_sets = {"wh": {}, "bh": {}}
    with concurrent.futures.ProcessPoolExecutor(24) as pool:
        for arch, _, uninit, reconfig, pack, inits in pool.map(scan, traces):
            for (thread, kind, register), count in uninit.items():
                output[arch]["reduce_uninit"][f"{thread} {kind} {register}"] += count
            for (source, template), counts in reconfig.items():
                total = output[arch]["reconfigure"].setdefault(
                    f"{source}<{template}>", collections.Counter()
                )
                total.update(counts)
            for (register, mask), count in pack.items():
                output[arch]["pack_reconfigure"][f"{register} {mask:#x}"] += count
            for (_, operation), records in inits.items():
                write_sets[arch].setdefault(operation, set()).add(
                    tuple(sorted(set(records)))
                )
    for arch, found in write_sets.items():
        output[arch]["binary_init_unpack"] = {
            "distinct_write_sets": {
                name: len(sets) for name, sets in sorted(found.items())
            },
            "sets_not_seen_for_add": {
                name: len(sets - found["add"]) for name, sets in sorted(found.items())
            },
            "write_sets_of_add": sorted(found["add"]),
        }
        fields = register_fields(arch)[False]
        output[arch]["pack_reconfigure"] = {
            key: {
                "count": count,
                "fields": [
                    name
                    for bits, name in fields[int(key.split()[0])]
                    if bits & int(key.split()[1], 16)
                ],
            }
            for key, count in sorted(
                output[arch]["pack_reconfigure"].items(),
                key=lambda item: int(item[0].split()[0]),
            )
        }
    with open(sys.argv[1], "w", encoding="utf-8") as out:
        json.dump(output, out, indent=1)
        out.write("\n")
    for arch in ("wh", "bh"):
        print(
            arch,
            json.dumps(
                {
                    key: value
                    for key, value in output[arch].items()
                    if key != "pack_reconfigure"
                }
            )[:2500],
        )


if __name__ == "__main__":
    main()
