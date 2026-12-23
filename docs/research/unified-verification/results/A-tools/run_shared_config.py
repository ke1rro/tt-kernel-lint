#!/usr/bin/env python3
"""Find Config words that more than one TRISC writes while running correct Compute API
kernels.

The kernels of run_api_kernels.py run on every thread. Each write is recorded with the
bits it covers, so a word is listed as overlapping only when two threads write the same
bits. Writes of the first phase are hardware startup.

Usage: run_shared_config.py --metal DIR --sfpi DIR --work DIR --out JSON
"""

import argparse
import json
from collections import defaultdict
from pathlib import Path

import tensix_trace
import trisc_build
from run_api_kernels import HEADERS, KERNELS, PAIRS, SINGLE_INPUT
from run_hook_experiments import CB, Harness


class WriteRecorder(tensix_trace.Machine):
    """Interpreter that also records (word, bits, mechanism, phase, source function) for
    each Config write."""

    def __init__(self, elf, constants, thread):
        self.writes = []
        super().__init__(elf, constants, thread)

    def record(self, index, mask, mechanism):
        self.writes.append((index, mask, mechanism, len(self.issued) - 2))

    def store(self, address, value, size):
        super().store(address, value, size)
        address &= tensix_trace.MASK32
        is_marker = tensix_trace.MARK_ADDRESS <= address < tensix_trace.MARK_ADDRESS + 4
        if address >= tensix_trace.CFG_BASE and not is_marker:
            self.record(
                (address - tensix_trace.CFG_BASE) >> 2,
                ((1 << (8 * size)) - 1) << ((address & 3) * 8),
                "RISC store",
            )

    def execute_tensix(self, word):
        op, body = word >> 24, word & 0xFFFFFF
        if op == 0xB0:
            count = 4 if body >> 15 & 1 else 1
            for index in range(count):
                self.record(
                    (self.cfg_base() + (body & 0x7FFF) & ~(count - 1)) + index,
                    tensix_trace.MASK32,
                    "WRCFG",
                )
        elif 0xB3 <= op <= 0xB6:
            self.record(
                self.cfg_base() + (body & 0xFF),
                ((body >> 16) & 0xFF) << 8 * (op - 0xB3),
                "RMWCIB",
            )
        elif op == 0x48:
            self.record(
                self.cfg_base()
                + self.constants["THCON_CFGREG_BASE_ADDR32"]
                + ((body >> 6) & 0x3FF),
                tensix_trace.MASK32,
                "REG2FLOP",
            )
        elif op == 0xB8:
            self.record(
                self.cfg_base() + (body & 0xFF), tensix_trace.MASK32, "CFGSHIFTMASK"
            )
        super().execute_tensix(word)


def marked(phases):
    """Return the source of a kernel with a marker before each phase and at the end."""
    steps = [f"MARK({number}); {phase}" for number, phase in enumerate(phases)]
    return " ".join([*steps, f"MARK({len(phases)});"])


def kernels():
    for name, steps in KERNELS.items():
        for pair, (a, b) in PAIRS.items():
            if name not in SINGLE_INPUT or pair == "same_format":
                yield (name, pair), [
                    step.format(a=CB[a], b=CB[b], o=CB["base"]) for step in steps
                ]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("--metal", "--sfpi", "--work", "--out"):
        parser.add_argument(option, type=Path, required=True)
    args = parser.parse_args()
    harness, report = Harness(args.metal, args.sfpi, args.work), {}
    for arch in ("wormhole", "blackhole"):
        words = harness.names(arch)[0]
        seen = defaultdict(lambda: defaultdict(lambda: [0, 0, set(), set()]))
        for thread in trisc_build.THREADS:
            family = {
                "thread": thread,
                "includes": [f"api/compute/{header}" for header in HEADERS],
            }
            cases = dict(kernels())
            body = "\n".join(
                f"CASE case_{i}() {{ {marked(phases)} }}"
                for i, phases in enumerate(cases.values())
            )
            elf_path, diagnostics = trisc_build.build(
                args.metal,
                args.sfpi,
                arch,
                thread,
                body,
                args.work / arch / f"shared_{thread}",
                family["includes"],
                False,
                False,
            )
            assert elf_path, diagnostics[:3000]
            elf = tensix_trace.Elf(elf_path, args.sfpi / "compiler/bin")
            for index, label in enumerate(cases):
                machine = WriteRecorder(
                    elf, harness.names(arch)[4], trisc_build.THREADS[thread]
                )
                assert machine.call("harness_reset")
                machine.writes.clear()
                assert machine.call(f"case_{index}")
                for word, mask, mechanism, phase in machine.writes:
                    entry = seen[word][thread]
                    entry[min(phase, 1)] |= mask
                    entry[2].add(mechanism)
                    if phase >= 1:
                        entry[3].add("/".join(label))
        rows = []
        for word, threads in sorted(seen.items()):
            if len(threads) < 2:
                continue
            masks = {thread: entry[0] | entry[1] for thread, entry in threads.items()}
            names = list(masks)
            overlap = 0
            for i, first in enumerate(names):
                for second in names[i + 1 :]:
                    overlap |= masks[first] & masks[second]
            fields = [name for name, mask in words.get(word, []) if mask & overlap]
            rows.append(
                {
                    "word": word,
                    "overlapping_bits": f"0x{overlap:08x}",
                    "overlapping_fields": sorted(set(fields)),
                    "threads": {
                        thread: {
                            "startup_bits": f"0x{entry[0]:08x}",
                            "later_bits": f"0x{entry[1]:08x}",
                            "mechanisms": sorted(entry[2]),
                            "later_kernels": sorted(entry[3])[:6],
                            "later_kernel_count": len(entry[3]),
                        }
                        for thread, entry in threads.items()
                    },
                }
            )
        report[arch] = rows
        print(
            arch,
            "words written by more than one thread:",
            len(rows),
            "with overlapping bits:",
            sum(int(row["overlapping_bits"], 16) != 0 for row in rows),
            flush=True,
        )
    args.out.write_text(json.dumps(report, indent=1) + "\n")


if __name__ == "__main__":
    main()
