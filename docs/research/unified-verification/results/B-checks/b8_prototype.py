"""Check B8. Runs the unmodified static solver of prototypes/contract on small kernels
and compares it with the unmodified monitor on the same source. The sources are
copied first, and their hashes are stored with the result. Usage: b8_prototype.py
--sanitizer DIR --build DIR --out FILE."""

import argparse
import hashlib
import json
import re
import shutil
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
PROTOTYPE = HERE.parents[1] / "prototypes/contract"
USE = 10
FRONTEND = ("main", "lowering", "profiles")
KERNEL_FLAGS = [
    "-std=c++17",
    "-O2",
    "-DCOMPILE_FOR_TRISC=0",
    "-fno-unroll-loops",
    "-fno-vectorize",
    "-fno-slp-vectorize",
]


def llvm_flags(*options):
    text = subprocess.run(
        ["llvm-config-20", *options], capture_output=True, text=True, check=True
    ).stdout
    return [
        flag for flag in text.split() if not re.match(r"-std=|-fno-exceptions", flag)
    ]


def snapshot(directory):
    copy = directory / "prototype"
    shutil.rmtree(copy, ignore_errors=True)
    for part in ("include", "lowering", "monitor", "static"):
        shutil.copytree(PROTOTYPE / part, copy / part)
    return copy, {
        str(f.relative_to(copy)): hashlib.sha256(f.read_bytes()).hexdigest()[:16]
        for f in sorted(copy.rglob("*"))
        if f.is_file()
    }


def build(sanitizer, directory, prototype):
    includes = [f"-I{prototype / 'include'}", f"-I{sanitizer}"]
    kernels, module = HERE / "b8_kernels.cpp", directory / "kernels.ll"
    subprocess.run(
        [
            "clang++-20",
            *KERNEL_FLAGS,
            f"-I{prototype / 'lowering'}",
            *includes,
            "-S",
            "-emit-llvm",
            kernels,
            "-o",
            module,
        ],
        check=True,
    )
    subprocess.run(
        [
            "clang++-20",
            *KERNEL_FLAGS,
            "-DLLK_SAN_ENABLE",
            f"-I{prototype / 'monitor'}",
            *includes,
            kernels,
            "-o",
            directory / "monitor",
        ],
        check=True,
    )
    sources = [
        HERE / "b8_solver_probe.cpp",
        *(
            f
            for f in sorted((prototype / "static").glob("*.cpp"))
            if f.stem not in FRONTEND
        ),
    ]
    subprocess.run(
        [
            "clang++-20",
            "-std=c++20",
            "-O2",
            f"-I{prototype / 'static'}",
            *includes,
            *sources,
            "-o",
            directory / "probe",
            *llvm_flags("--cxxflags"),
            *llvm_flags("--ldflags", "--libs"),
        ],
        check=True,
    )
    return module


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitizer", type=Path, required=True)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    args.build.mkdir(parents=True, exist_ok=True)
    prototype, hashes = snapshot(args.build)
    module = build(args.sanitizer, args.build, prototype)
    static = json.loads(
        subprocess.run(
            [args.build / "probe", module], capture_output=True, text=True, check=True
        ).stdout
    )
    lines = subprocess.run(
        [args.build / "monitor"], capture_output=True, text=True, check=True
    ).stdout.splitlines()
    monitor = {}
    for name, argument, reports, undecided in (line.split() for line in lines):
        monitor.setdefault(name, {})[argument] = {
            "reports": int(reports),
            "undecided": int(undecided),
        }
    for entry in static.values():
        entry["sites"] = [s for s in entry["sites"] if s["kind"] == USE] or [
            entry["sites"][-1]
        ]
    output = {"prototype_sources": hashes, "static": static, "monitor": monitor}
    args.out.write_text(json.dumps(output, indent=1) + "\n")
    print(json.dumps(output))


if __name__ == "__main__":
    main()
