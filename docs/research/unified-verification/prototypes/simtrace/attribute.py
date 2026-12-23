#!/usr/bin/env python3
"""Attribute records of a TTSIM_TRACE file to source functions.

Each record holds the pc and the instruction word of the RISC-V instruction that caused
it. A KRN record gives the load address of the kernel. The kernel ELF is the one, among
the ELFs of the same thread in the JIT cache, whose text holds the recorded words at the
recorded offsets. Each address then expands to its inline stack from DWARF, and the call
context of the record adds the inline stacks of the call sites of the enclosing out-of-
line functions.

usage: attribute.py TRACE CACHE_DIR [--kinds CFG,THD,...]     prints one JSON object per
       record
"""

import argparse
import collections
import functools
import json
import pathlib
import struct
import subprocess

ADDR2LINE = (
    "/home/user/ttkl-env/tt-metal/runtime/sfpi/compiler/bin/riscv-tt-elf-addr2line"
)
FIELDS = (
    "seq clock tile kind thread hart via pc word region inst reg bank old new mask ctx"
).split()
HEX_FIELDS = {"pc", "word", "region", "inst", "old", "new", "mask"}


def read_trace(path):
    with open(path, encoding="ascii", errors="replace") as lines:
        for line in lines:
            values = line.rstrip("\n").split("\t")
            if line.startswith("#") or len(values) != len(FIELDS):
                continue
            yield {
                name: (
                    value
                    if name in ("kind", "via")
                    else int(value, 16 if name in HEX_FIELDS else 10)
                )
                for name, value in zip(FIELDS, values)
            }


class KernelElf:
    """Text section of one TRISC ELF of the JIT cache."""

    def __init__(self, path):
        self.path = path
        data = path.read_bytes()
        self.entry = struct.unpack_from("<I", data, 24)[0]
        (table,) = struct.unpack_from("<I", data, 32)
        size, count, names = struct.unpack_from("<HHH", data, 46)
        sections = [
            struct.unpack_from("<10I", data, table + size * index)
            for index in range(count)
        ]
        strings = sections[names][4]
        for name, _, _, address, offset, length, *_ in sections:
            start = strings + name
            if data[start : data.index(b"\0", start)] == b".text":
                self.address, self.text = address, data[offset : offset + length]

    def word(self, pc):
        offset = pc - self.address
        return (
            struct.unpack_from("<I", self.text, offset)[0]
            if 0 <= offset <= len(self.text) - 4
            else None
        )


@functools.lru_cache(maxsize=None)
def kernel_elfs(cache_dir, thread):
    paths = sorted(
        pathlib.Path(cache_dir).glob(
            f"*/kernels/*/*/trisc{thread}/trisc{thread}.elf.xip.elf"
        )
    )
    return tuple(KernelElf(path) for path in paths)


def split_runs(records):
    """Yield (thread, entry pc, records) for each kernel run of each thread and tile."""
    open_runs = {}
    for record in records:
        key = (record["tile"], record["hart"])
        if record["kind"] == "KRN" and record["hart"] in (1, 2, 3):
            if key in open_runs:
                yield open_runs.pop(key)
            if record["reg"] == 1:
                open_runs[key] = (record["hart"] - 1, record["new"], [])
        elif key in open_runs:
            open_runs[key][2].append(record)
    yield from open_runs.values()


def select_elf(cache_dir, thread, entry, records):
    """Return (elf, matching words, distinct words).

    Ties between identical texts go to the first path.
    """
    words = {(record["pc"], record["word"]) for record in records if record["pc"]}
    scored = [
        (sum(elf.word(pc - entry + elf.entry) == word for pc, word in words), elf)
        for elf in kernel_elfs(cache_dir, thread)
    ]
    best = max(scored, key=lambda pair: pair[0], default=(0, None))
    return best[1], best[0], len(words)


@functools.lru_cache(maxsize=None)
def symbolize(path, addresses):
    """Map each address to its inline stack of (function, file, line).

    The innermost function comes first.
    """
    output = subprocess.run(
        [ADDR2LINE, "-a", "-i", "-f", "-C", "-e", path],
        input="\n".join(hex(address) for address in addresses),
        text=True,
        capture_output=True,
        check=True,
    ).stdout.splitlines()
    stacks, index = {}, 0
    while index < len(output):
        if output[index].startswith("0x"):
            stack = stacks.setdefault(int(output[index], 16), [])
            index += 1
            continue
        file, _, line = output[index + 1].partition(" ")[0].rpartition(":")
        stack.append((output[index], file, int(line) if line.isdigit() else 0))
        index += 2
    return stacks


def attribute(trace, cache_dir, kinds=None):
    """Yield (record, run information, inline stack)."""
    for thread, entry, records in split_runs(read_trace(trace)):
        elf, matched, total = select_elf(cache_dir, thread, entry, records)
        selected = [
            record for record in records if kinds is None or record["kind"] in kinds
        ]
        run = {
            "thread": thread,
            "elf": str(elf.path) if elf else None,
            "matched_words": matched,
            "words": total,
        }
        if elf is None:
            yield from ((record, run, []) for record in selected)
            continue
        contexts = {
            record["reg"]: (record["old"], record["new"])
            for record in records
            if record["kind"] == "CTX"
        }
        pcs = {record["pc"] for record in selected} | {
            call_pc for _, call_pc in contexts.values()
        }
        stacks = (
            symbolize(
                str(elf.path), tuple(sorted(pc - entry + elf.entry for pc in pcs))
            )
            if pcs
            else {}
        )
        for record in selected:
            stack = list(stacks[record["pc"] - entry + elf.entry])
            context = record["ctx"]
            while context:
                context, call_pc = contexts[context]
                stack += stacks[call_pc - entry + elf.entry]
            yield record, run, stack


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace")
    parser.add_argument("cache_dir")
    parser.add_argument("--kinds")
    options = parser.parse_args()
    kinds = set(options.kinds.split(",")) if options.kinds else None
    unmatched = collections.Counter()
    for record, run, stack in attribute(options.trace, options.cache_dir, kinds):
        unmatched[(run["elf"], run["matched_words"], run["words"])] += 1
        print(
            json.dumps(
                {
                    **record,
                    "stack": [
                        f"{name} {pathlib.Path(file).name}:{line}"
                        for name, file, line in stack
                    ],
                }
            )
        )
    for (elf, matched, total), count in unmatched.items():
        print(
            json.dumps(
                {"elf": elf, "matched_words": matched, "words": total, "records": count}
            )
        )


if __name__ == "__main__":
    main()
