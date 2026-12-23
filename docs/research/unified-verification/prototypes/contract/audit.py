"""List the writes to persistent Tensix state that no hook reports, grouped by the
function that makes them.

usage: audit.py OUT.json {wh,bh} LOG... [--jobs N]
LOG is a JIT log of a run; every compute kernel in it is lowered for each thread.
Register fields are named with
cfg_defines.h. A write counts as reported when an enclosing function contains a
lifecycle hook, whatever the hook says.
"""

import argparse
import collections
import json
import re
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
ENV = Path("/home/user/ttkl-env")
DEFINES = {"wh": "wormhole/wormhole_b0_defines", "bh": "blackhole"}
OVERLAY = {"wh": "wormhole", "bh": "blackhole"}
THREADS = ("unpack", "math", "pack")
KERNEL_FRAMES = {"_start", "run_kernel", "kernel_main"}


def fields(target):
    """Return {space: {address: [(mask, name)]}}. The THREAD section of cfg_defines.h is
    a separate address space."""
    text = (
        ENV
        / f"tt-metal/tt_metal/hw/inc/internal/tt-1xx/{DEFINES[target]}/cfg_defines.h"
    ).read_text()
    result = {
        "config": collections.defaultdict(list),
        "thread-config": collections.defaultdict(list),
    }
    space, masks = "config", dict(
        re.findall(r"#define (\w+)_MASK (0x[0-9a-fA-F]+)", text)
    )
    for line in text.splitlines():
        if section := re.match(r"// Registers for (\w+)", line):
            space = "thread-config" if section.group(1) == "THREAD" else "config"
        elif found := re.match(r"#define (\w+)_ADDR32 (\d+)\s*$", line):
            name, address = found.group(1), int(found.group(2))
            if name in masks:
                result[space][address].append((int(masks[name], 16), name))
    base = int(re.search(r"#define THCON_CFGREG_BASE_ADDR32 (\d+)", text).group(1))
    result["thcon"] = {
        address - base: names
        for address, names in result["config"].items()
        if address >= base
    }
    return result


def lower(log, target, thread):
    command = [ENV / "uv-build/uvc", "--jit-log", log, "--role", thread, "--footprint"]
    command += [f"--overlay={ENV / 'overlay-run' / OVERLAY[target] / 'overlay.tsv'}"]
    command += [f"-I{HERE / name}" for name in ("lowering", "include")]
    child = subprocess.run(command, capture_output=True, text=True)
    return [
        json.loads(line) for line in child.stdout.splitlines()
    ], child.stderr.strip()[-300:]


def name_write(write, names):
    places = names.get(write["space"], {}).get(write.get("address"), [])
    matched = [name for mask, name in places if mask & write["mask"]]
    if matched:
        return matched
    return [f"{write['space']}[{write.get('address', '?')}]"]


def entry_function(stack):
    """Return the LLK function that the compute API or the kernel calls, or the
    outermost function below the kernel."""
    functions = [frame.split("@")[0].split("<")[0].split("::")[-1] for frame in stack]
    called = [name for name in functions if name not in KERNEL_FRAMES]
    library = [name for name in called if name.lstrip("_").startswith("llk_")]
    return (library or called or functions)[-1]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("output")
    parser.add_argument("target", choices=DEFINES)
    parser.add_argument("logs", nargs="+")
    parser.add_argument("--jobs", type=int, default=32)
    args = parser.parse_args()
    names = fields(args.target)
    counts, failures = collections.Counter(), []
    groups = collections.defaultdict(
        lambda: {"kernels": set(), "fields": set(), "threads": set()}
    )
    with ThreadPoolExecutor(args.jobs) as pool:
        jobs = [
            (log, thread, pool.submit(lower, log, args.target, thread))
            for log in args.logs
            for thread in THREADS
        ]
        for log, thread, job in jobs:
            threads, error = job.result()
            if error:
                failures.append([Path(log).name, thread, error])
            for lowered in threads:
                for write in lowered["writes"]:
                    status = "reported" if "hook" in write else "unreported"
                    counts[f"{status} {write['space']}"] += 1
                    group = groups[(status, entry_function(write["stack"]))]
                    group["kernels"].add(lowered["kernel"])
                    group["threads"].add(thread)
                    group["fields"].update(name_write(write, names))
    record = {
        "target": args.target,
        "logs": len(args.logs),
        "failures": failures,
        "writes": dict(sorted(counts.items())),
        "functions": [
            {
                "status": status,
                "function": function,
                **{key: sorted(value) for key, value in group.items()},
            }
            for (status, function), group in sorted(groups.items())
        ],
    }
    Path(args.output).write_text(json.dumps(record, indent=1) + "\n")
    print(
        json.dumps({key: record[key] for key in ("target", "logs", "writes")}),
        len(failures),
        "failures",
    )
    for entry in record["functions"]:
        if entry["status"] == "unreported":
            print(
                f"  {entry['function']:44} {'/'.join(entry['threads']):12} "
                f"n={len(entry['kernels']):3} {', '.join(entry['fields'][:6])[:200]}"
            )


if __name__ == "__main__":
    main()
