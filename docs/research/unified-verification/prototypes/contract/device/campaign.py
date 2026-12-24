"""Run kernel cases on a simulator under several schedules and record the outcome and
the monitor reports.

usage: campaign.py CASES.py OUT.json {wh,bh,card} {off,monitor,sanitizer} [--jobs N]
[--only NAME]... [--keep DIR]
The target card is Blackhole silicon. It only runs the cases that the case file lists in
SAFE_ON_DEVICE.
With --keep, DIR/NAME.log and DIR/NAME.cache hold the JIT compile commands and the
generated files of each case.
A case file yields (name, source) pairs from cases(source). RUNS may give {name:
{"arguments", "inputs", "outputs", "buffers"}}:
the runtime arguments, the first value of each input as Float16_b, the number of output
tiles, and the data format of each additional circular buffer by its index.
"""

import argparse
import importlib.util
import json
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from decode import logs

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[5]
ENV = Path("/home/user/ttkl-env")
REGION = {"wh": 14112, "bh": 14304, "card": 14304}
MONITORED = {"wh": "wormhole", "bh": "blackhole", "card": "blackhole"}
SCHEDULES = {
    "even": (0, 0, 0, 0),
    "slow_reader": (4000, 0, 0, 0),
    "slow_unpack": (0, 6000, 0, 0),
    "slow_math": (0, 0, 6000, 0),
    "slow_pack": (0, 0, 0, 6000),
}
DEFAULT_RUN = {"arguments": [2, 1], "inputs": [0x3F80, 0x4000], "outputs": 1}
INPUTS = 4
DEADLINE = 6.0
LOGS_WORD = int(
    subprocess.run(
        [ENV / "device-build/layout"], capture_output=True, text=True, check=True
    ).stdout
)


def load(path):
    spec = importlib.util.spec_from_file_location(Path(path).stem, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def with_delays(source, first):
    entry = re.search(r"void kernel_main\(\)\s*\{", source)
    delays = "".join(
        f" {macro}((ckernel::wait(get_arg_val<uint32_t>({first + i}))));"
        for i, macro in enumerate(("UNPACK", "MATH", "PACK"))
    )
    return source[: entry.end()] + delays + source[entry.end() :]


def run(name, source, plan, target, mode, directory):
    kernel = directory / f"{name}.cpp"
    kernel.write_text(with_delays(source, len(plan["arguments"])))
    tree = ENV / (f"metal-ttc-{MONITORED[target]}" if mode == "monitor" else "tt-metal")
    settings = [f"TT_METAL_HOME={tree}", f"TT_METAL_RUNTIME_ROOT={tree}"]
    prints = directory / f"{name}.print"
    if mode != "off":
        settings.append("TT_METAL_LLK_SANITIZER=1")
    if mode == "sanitizer":
        settings += ["TT_METAL_DPRINT_CORES=all", f"TT_METAL_DPRINT_FILE={prints}"]
    runner = [
        str(ENV / "device-build/runner"),
        str(kernel),
        str(HERE / "reader.cpp"),
        str(HERE / "writer.cpp"),
    ]
    runner += [
        str(REGION[target]),
        str(INPUTS),
        ",".join(map(str, plan["inputs"])),
        str(plan["outputs"]),
        str(DEADLINE),
    ]
    runner += [
        ",".join(map(str, plan["arguments"])),
        *(",".join(map(str, s)) for s in SCHEDULES.values()),
        *(f"--buffer={i},{f}" for i, f in plan.get("buffers", {}).items()),
    ]
    command = [
        sys.executable,
        str(HERE.parents[1] / "corpus/run.py"),
        name,
        target,
        "--timeout",
        "90",
    ]
    command += [
        "--out",
        str(directory),
        *(x for item in settings for x in ("--set", item)),
        "--",
        *runner,
    ]
    subprocess.run(command, check=True, stdout=subprocess.DEVNULL)
    text = (directory / f"{name}.log").read_text(errors="replace")
    launches = [
        json.loads(line[7:]) for line in text.splitlines() if line.startswith("RESULT ")
    ]
    record = {"schedules": {}}
    for schedule, launch in zip(SCHEDULES, launches):
        entry = {"done": launch["done"], "received": launch["received"][0]}
        entry["tiles"] = [
            f"{word}+{content}" if content else word
            for word, content in zip(launch["tiles"][::2], launch["tiles"][1::2])
        ]
        if mode == "monitor":
            entry["monitor"] = logs(launch["region"], LOGS_WORD)
        record["schedules"][schedule] = entry
    if len(launches) < len(SCHEDULES) and (not launches or launches[-1]["done"]):
        errors = re.findall(r"ERROR: \w+: .*", text) or re.findall(
            r".*(?: error: |TT_THROW:).*", text
        )
        entry = {"done": False, "abort": errors[-1][:300] if errors else text[-300:]}
        progress = [
            json.loads(line[9:])
            for line in text.splitlines()
            if line.startswith("PROGRESS ")
        ]
        if mode == "monitor" and progress and progress[-1]["launch"] == len(launches):
            entry["monitor"] = logs(progress[-1]["region"], LOGS_WORD)
        record["schedules"][list(SCHEDULES)[len(launches)]] = entry
    if mode == "sanitizer":
        printed = prints.read_text(errors="replace") if prints.exists() else ""
        record["sanitizer"] = printed.splitlines()
    return record


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("cases")
    parser.add_argument("output")
    parser.add_argument("target", choices=REGION)
    parser.add_argument("mode", choices=("off", "monitor", "sanitizer"))
    parser.add_argument("--jobs", type=int, default=6)
    parser.add_argument("--only", action="append")
    parser.add_argument("--keep", type=Path)
    args = parser.parse_args()
    module = load(args.cases)
    source = (ROOT / "example_kernel/device/compute/add_compute.cpp").read_text()
    plans = getattr(module, "RUNS", {})
    with tempfile.TemporaryDirectory(dir=ENV / "runs") as temporary, ThreadPoolExecutor(
        1 if args.target == "card" else args.jobs
    ) as pool:
        directory = args.keep or Path(temporary)
        directory.mkdir(parents=True, exist_ok=True)
        futures = {
            name: pool.submit(
                run,
                name,
                text,
                DEFAULT_RUN | plans.get(name, {}),
                args.target,
                args.mode,
                directory,
            )
            for name, text in module.cases(source)
            if (args.only is None or name in args.only)
            and (args.target != "card" or name in module.SAFE_ON_DEVICE)
        }
        results = {name: future.result() for name, future in futures.items()}
    record = {
        "suite": Path(args.cases).stem,
        "target": args.target,
        "mode": args.mode,
        "schedules": SCHEDULES,
        "cases": results,
    }
    Path(args.output).write_text(json.dumps(record, indent=1) + "\n")
    aborted = sum(
        any("abort" in entry for entry in result["schedules"].values())
        for result in results.values()
    )
    print(
        f"{args.target} {args.mode}: {len(results)} cases, {aborted} ended by an abort"
    )


if __name__ == "__main__":
    main()
