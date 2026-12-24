#!/usr/bin/env python3
"""Compare ELF size and simulated kernel time of three builds of the same programs.

usage: overhead.py run            runs the WH TTNN programs with print, and with print
                                  and sanitizer, tracing only kernel entry and exit
       overhead.py report OUT.json
Modes: off (the corpus run), print (device print enabled, hooks off), sanitizer (device
print and hooks on), monitor (the contract monitor, which needs no device print; its
runs come from ../contract/monitor_corpus.py). Time is the simulated clock from kernel
entry to exit of a TRISC,
so it includes waiting for other threads. ttsim is not cycle accurate."""

import collections
import json
import pathlib
import statistics
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "simtrace"))
from attribute import read_trace  # noqa: E402
from rebuild import fingerprint, loaded_sections  # noqa: E402

CORPUS = pathlib.Path("/home/user/ttkl-env/corpus")
FOLDERS = {
    "off": CORPUS / "wh",
    "print": CORPUS / "wh-print",
    "sanitizer": CORPUS / "wh-print-sanitizer",
    "monitor": CORPUS / "wh-monitor",
}
SKIP = "CFG,CRD,THD,GPR,MOP,MPZ,RPL,SFC,SMI,SMP,SMG,ADC,RWC,CTX,MRK"
ROLES = ("unpack", "math", "pack")


def run():
    for mode in tuple(FOLDERS)[1:]:
        command = [
            "python3",
            str(HERE / "capture.py"),
            "wh",
            "--suite",
            "ttnn",
            "--out",
        ]
        command += [str(FOLDERS[mode]), "--set", f"TTSIM_TRACE_SKIP={SKIP}"]
        command += ["--set", "TT_METAL_DPRINT_CORES=all"]
        if mode == "sanitizer":
            command += ["--set", "TT_METAL_LLK_SANITIZER=1"]
        subprocess.run(command, check=True)


def elf_sizes(folder, program):
    """Return {(kernel, fingerprint, thread): {section: bytes}} for the TRISC ELFs."""
    sizes = {}
    for path in (folder / f"{program}.cache").glob("*/kernels/*/*/trisc?/trisc?.elf"):
        variant = fingerprint(path.parents[1])
        sizes[path.parts[-4], variant, int(path.parts[-2][-1])] = {
            name: size for name, (size, _) in loaded_sections(path).items()
        }
    return sizes


def kernel_clocks(folder, program):
    """Return the summed simulated time of each thread over all kernel runs."""
    clocks, entered = collections.Counter(), {}
    for record in read_trace(folder / f"{program}.trace"):
        if record["kind"] != "KRN" or not 1 <= record["hart"] <= 3:
            continue
        key = (record["tile"], record["hart"])
        if record["reg"] == 1:
            entered[key] = record["clock"]
        elif key in entered:
            clocks[ROLES[record["hart"] - 1]] += record["clock"] - entered.pop(key)
    return clocks


def quartiles(values):
    low, middle, high = statistics.quantiles(values, n=4)
    return {
        "median": round(middle, 4),
        "q1": round(low, 4),
        "q3": round(high, 4),
        "min": round(min(values), 4),
        "max": round(max(values), 4),
        "n": len(values),
    }


def report(path):
    programs = []
    for record in sorted(FOLDERS["sanitizer"].glob("*.json")):
        exits = [
            json.loads((folder / record.name).read_text())["exit"]
            for folder in FOLDERS.values()
        ]
        if not any(exits):
            programs.append(record.stem)
    text = collections.defaultdict(list)
    data = collections.defaultdict(list)
    time = collections.defaultdict(list)
    seen, rows = set(), []
    for program in programs:
        sizes = {mode: elf_sizes(folder, program) for mode, folder in FOLDERS.items()}
        for key in set.intersection(*(set(size) for size in sizes.values())) - seen:
            seen.add(key)
            row = {mode: sizes[mode][key] for mode in FOLDERS}
            rows.append(
                {
                    "kernel": key[0],
                    "variant": key[1],
                    "role": ROLES[key[2]],
                    "sections": row,
                }
            )
            for mode, sections in row.items():
                text[mode, ROLES[key[2]]].append(sections.get(".text", 0))
                data[mode, ROLES[key[2]]].append(
                    sections.get(".data", 0) + sections.get(".bss", 0)
                )
        clocks = {
            mode: kernel_clocks(folder, program) for mode, folder in FOLDERS.items()
        }
        for role in ROLES:
            if clocks["off"][role]:
                for mode in tuple(FOLDERS)[1:]:
                    time[mode, role].append(clocks[mode][role] / clocks["off"][role])
    result = {
        "programs": len(programs),
        "elfs": len(seen),
        "text_bytes": {},
        "data_bytes": {},
        "text_growth_over_print": {},
        "simulated_time_ratio_to_off": {},
        "kernels": rows,
    }
    for role in ROLES:
        for mode in FOLDERS:
            result["text_bytes"][f"{role} {mode}"] = quartiles(text[mode, role])
            result["data_bytes"][f"{role} {mode}"] = quartiles(data[mode, role])
        growth = [a / b for a, b in zip(text["sanitizer", role], text["print", role])]
        result["text_growth_over_print"][role] = quartiles(growth)
        for mode in tuple(FOLDERS)[1:]:
            result["simulated_time_ratio_to_off"][f"{role} {mode}"] = quartiles(
                time[mode, role]
            )
    pathlib.Path(path).write_text(json.dumps(result, indent=1) + "\n")
    result.pop("kernels")
    print(json.dumps(result))


if __name__ == "__main__":
    if sys.argv[1] == "run":
        run()
    else:
        report(sys.argv[2])
