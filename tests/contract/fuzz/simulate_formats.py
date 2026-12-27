#!/usr/bin/env python3
"""Compare the oracle of source_formats.py with a simulated chip.

usage: simulate_formats.py OUT.json --arch ARCH [--jobs N] [--step N]

Run it with the Python of a built TT-Metal tree. Set TT_METAL_HOME to this tree,
TT_METAL_SIMULATOR to the libttsim.so of ARCH with its soc_descriptor.yaml beside it,
and TT_METAL_SLOW_DISPATCH_MODE to 1. Never run it on a card: some kernels are wrong on
purpose.

It runs the kernels of source_formats.py whose formats the host can give to a buffer
and whose tiles have one format,
and compares the packed tile with the one of the same kernel without the foreign format.
The simulator ends the process at an operation that it calls undefined or unsupported.
Such a kernel counts as "refused". This does not show what happens on a chip.

A kernel has no reference if the reference is refused, gives a tile of zeros, or is
itself wrong according to the oracle. A copy of UInt16 into a 32-bit destination
register of Wormhole has none, either: the packer does not read the half with the tile.

The exit status is 1 if the oracle calls a kernel satisfied that gives another tile or
has undefined behavior, or if it calls one wrong that gives the same tile.
"""

import argparse
import collections
import concurrent.futures
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import run_card  # noqa: E402
import source_formats  # noqa: E402

TENSORS = {
    4: ("float32", "fine"),
    5: ("bfloat16", "spread"),
    6: ("bfloat8_b", "spread"),
    7: ("bfloat4_b", "spread"),
    8: ("int32", "ramp"),
    9: ("uint16", "bits"),
    30: ("uint8", "ramp"),
}
ZEROS = hashlib.sha256(bytes(8 * 1024)).hexdigest()[:16]
CHUNK = 12
TIMEOUT = 600
REASON = re.compile(r"\b(\w+(?:Behavior|Functionality)): (.*)")


def case_of(job):
    """Return the case for run_card.run_case. The reference uses one format only."""
    _, wide, name, scenario, tile, other = job
    text = run_card.packed(source_formats.kernel(name, scenario, tile))
    data_format, fill = TENSORS[tile]
    tiles = [(data_format, fill, 1)] * 2
    options = {"output": data_format, "wide": wide}
    texts = {"it": (text, "reference")}
    last = [(TENSORS[number][0], "ramp", 0) for number in (tile, other)]
    return [(texts, [*tiles, entry], 1, options) for entry in last]


def run_jobs(source, target):
    """Run the jobs of a file and note the start and the result of each one."""
    import ttnn

    device = ttnn.open_device(device_id=0)
    with target.open("a") as lines:
        for number, job in json.loads(source.read_text()):
            for part, case in enumerate(case_of(job)):
                print(json.dumps([number, part, None]), file=lines, flush=True)
                tile = run_card.run_case(device, case, 1)["it"]["tiles"][0]
                print(json.dumps([number, part, tile]), file=lines, flush=True)
    ttnn.close_device(device)


def run_chunk(jobs):
    """Return what each job gave: a pair of tiles, or the reasons of the simulator."""
    results = {number: [None, None] for number, _ in jobs}
    waiting = list(jobs)
    with tempfile.TemporaryDirectory() as directory:
        source, target = Path(directory, "jobs.json"), Path(directory, "results.txt")
        while waiting:
            source.write_text(json.dumps(waiting))
            target.write_text("")
            command = [sys.executable, __file__, target, "--jobs-of", source]
            child = subprocess.run(
                command,
                cwd=directory,
                timeout=TIMEOUT,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
            )
            records = [json.loads(line) for line in target.read_text().splitlines()]
            for number, part, tile in records:
                results[number][part] = tile
            if not child.returncode and records and records[-1][2]:
                break
            reason = REASON.search(child.stdout)
            text = " ".join(reason.groups()) if reason else child.stdout[-300:]
            if not records:
                raise RuntimeError(child.stdout[-2000:])
            number, part, _ = records[-1]
            results[number][part] = text
            waiting = waiting[[entry[0] for entry in waiting].index(number) + 1 :]
    return results


def judge(job, reference, tile):
    """Return the outcome of a kernel, and whether it contradicts the oracle."""
    wanted = source_formats.wanted_verdict(*job)
    is_proof = isinstance(reference, dict) and reference["sha256"] != ZEROS
    arch, wide, name, _, tile_format, _ = job
    if (arch, wide, tile_format) == ("wh", True, source_formats.UINT16):
        is_proof &= source_formats.OPERATIONS[name].does != "copy"
    if source_formats.wanted_verdict(*job[:-1], job[-2]) != "satisfied" or not is_proof:
        return "no reference", False
    if not isinstance(tile, dict):
        return "refused", wanted == "satisfied" and tile.startswith("Undefined")
    same = tile["sha256"] == reference["sha256"]
    return (
        ("same", wanted != "satisfied") if same else ("differs", wanted == "satisfied")
    )


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("out", type=Path)
    parser.add_argument("--arch", choices=("wh", "bh"))
    parser.add_argument("--jobs", type=int, default=8)
    parser.add_argument("--step", type=int, default=1)
    parser.add_argument("--jobs-of", type=Path, help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.jobs_of:
        run_jobs(args.jobs_of, args.out)
        return 0
    if not args.arch or not os.environ.get("TT_METAL_SIMULATOR"):
        parser.error("name an architecture, and set TT_METAL_SIMULATOR")
    jobs = [
        job
        for job in source_formats.all_jobs((args.arch,))
        if job[4] in TENSORS and job[5] in TENSORS and job[3] != "second tile"
    ][:: args.step]
    numbered = list(enumerate(jobs))
    chunks = [
        numbered[first :: len(jobs) // CHUNK + 1]
        for first in range(len(jobs) // CHUNK + 1)
    ]
    results = {}
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for part in pool.map(run_chunk, chunks):
            results |= part
    records = []
    for number, job in numbered:
        arch, wide, name, scenario, tile, other = job
        wanted = source_formats.wanted_verdict(*job)
        outcome, contradicts = judge(job, *results[number])
        records.append(
            {
                "arch": arch,
                "destination": "32 bits" if wide else "16 bits",
                "operation": name,
                "configured": scenario,
                "tile": source_formats.NAMES[tile],
                "other": source_formats.NAMES[other],
                "oracle": wanted,
                "simulator": outcome,
                "contradicts": contradicts,
                "reason": [r for r in results[number] if isinstance(r, str)][:1],
            }
        )
    counts = collections.Counter((r["oracle"], r["simulator"]) for r in records)
    wrong = [record for record in records if record["contradicts"]]
    print(f"{len(records)} kernels, {len(wrong)} contradictions")
    for (wanted, outcome), count in sorted(counts.items()):
        print(f"{count:6} {wanted} | {outcome}")
    reasons = collections.Counter(
        (r["oracle"], r["simulator"], *r["reason"]) for r in records if r["reason"]
    )
    for reason, count in reasons.most_common(40):
        print(f"{count:6}", *reason, sep=" | ")
    for record in wrong[:40]:
        print(*record.values(), sep=" | ")
    args.out.write_text(json.dumps(records, indent=1) + "\n")
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main())
