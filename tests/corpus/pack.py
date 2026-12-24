#!/usr/bin/env python3
"""Pack captured TT-Metal JIT contexts into the portable corpus files of this directory.

usage: pack.py MANIFEST TT_METAL_ROOT SFPI_ROOT OUT_DIR [--suite NAME] [--jobs N]

MANIFEST is the output of prototypes/corpus/manifest.py, plain or gzip. TT_METAL_ROOT
and SFPI_ROOT are the directories that the captured logs name. For each context the
script keeps the compile command and the files that a preprocessor run of Clang 20
reads. Files of TT-Metal must be tracked by Git there and files of SFPI are part of its
release, so only the generated files are stored. Paths are replaced by placeholders, see
unpack.py.
"""

import argparse
import concurrent.futures
import gzip
import hashlib
import json
import lzma
import os
import re
import subprocess
import sys
from pathlib import Path

from unpack import CAPTURE, FORMAT, HOLDOUT_RULE, METAL, SFPI, is_holdout

ROLES = ("unpack", "math", "pack")
MARKER = "g++ compile cmd: "
LOCATION = re.compile(r" \([\w.]+:\d+\)$")
COLOUR = re.compile(r"\x1b\[[0-9;]*m")
KERNEL_NAME = re.compile(r'^-DFULL_KERNEL_NAME="([^/"]+)/(\d+)/?"$')
FAMILY = re.compile(r"/operations/(.+?)/(?:device|kernels)/")
PREPROCESSOR_OPTIONS = ("-I", "-D", "-U")
SYSTEM_INCLUDES = (
    "compiler/riscv-tt-elf/include/c++/15.1.0",
    "compiler/riscv-tt-elf/include/c++/15.1.0/riscv-tt-elf/{multilib}",
    "compiler/riscv-tt-elf/include/c++/15.1.0/backward",
    "compiler/lib/gcc/riscv-tt-elf/15.1.0/include",
    "compiler/lib/gcc/riscv-tt-elf/15.1.0/include-fixed",
    "compiler/riscv-tt-elf/include",
)
MULTILIBS = {"wh": "wh-ilp32", "bh": "bh-ilp32"}


def commands_of(log):
    """Map (kernel, variant, role) to the arguments of its first compile command."""
    commands = {}
    for line in log.read_text(encoding="utf-8", errors="replace").splitlines():
        if MARKER not in line:
            continue
        text = COLOUR.sub("", line.split(MARKER, 1)[1]).rstrip()
        arguments = LOCATION.sub("", text).split()
        names = [match for match in map(KERNEL_NAME.match, arguments) if match]
        threads = [a for a in arguments if a.startswith("-DCOMPILE_FOR_TRISC=")]
        if names and threads and "-DKERNEL_BUILD" in arguments:
            role = ROLES[int(threads[0].rsplit("=", 1)[1])]
            commands.setdefault((*names[0].groups(), role), arguments)
    return commands


def files_read(arch, arguments, directory, sfpi, clang):
    """List the files that Clang opens to preprocess the translation unit."""
    source = arguments[arguments.index("-o") + 2]
    command = [clang, "--target=riscv32-unknown-elf", "-std=c++20", "-nostdinc", "-w"]
    for include in SYSTEM_INCLUDES:
        command += ["-isystem", str(sfpi / include.format(multilib=MULTILIBS[arch]))]
    for index, argument in enumerate(arguments):
        if argument.startswith(PREPROCESSOR_OPTIONS):
            command.append(argument)
        elif argument == "-include":
            command += [argument, arguments[index + 1]]
    child = subprocess.run(
        [*command, "-M", source], cwd=directory, capture_output=True, text=True
    )
    if child.returncode != 0:
        raise SystemExit(f"{directory}: {child.stderr[-2000:]}")
    names = child.stdout.replace("\\\n", " ").split(":", 1)[1].split()
    return {Path(os.path.normpath(directory / name)) for name in names}


def pack_context(entry, arguments, metal, sfpi, tracked, clang):
    index = arguments.index("-o")
    directory = Path(arguments[index + 1]).parent
    kernel = directory.parent
    pch = Path(arguments[arguments.index("-include") + 1]).parent
    if kernel.parts[-2:] != (entry["kernel"], entry["variant"]) or (
        pch.parent.name != "pch"
    ):
        raise SystemExit(f"{directory}: unexpected layout of the JIT cache")
    places = [
        (str(kernel), f"{CAPTURE}/kernels/{entry['kernel']}/{entry['variant']}"),
        (str(pch), f"{CAPTURE}/pch/{pch.name}"),
        (str(sfpi), SFPI),
        (str(metal), METAL),
    ]

    def portable(text):
        for path, placeholder in places:
            text = text.replace(path, placeholder)
        return text

    files, contents = {}, {}
    for path in files_read(entry["arch"], arguments, directory, sfpi, clang):
        if path.is_relative_to(sfpi):
            continue
        if path.is_relative_to(metal):
            if str(path.relative_to(metal)) not in tracked:
                raise SystemExit(f"{path}: not part of the TT-Metal revision")
            continue
        if not path.is_relative_to(kernel) and not path.is_relative_to(pch):
            raise SystemExit(f"{path}: outside of the capture")
        text = portable(path.read_text(encoding="utf-8"))
        digest = hashlib.sha256(text.encode()).hexdigest()
        files[portable(str(path))], contents[digest] = digest, text
    arguments = list(arguments)
    arguments[index + 1] = f"{directory}/trisck.o"
    arguments[arguments.index("-MF") + 1] = f"{directory}/trisck.d"
    command = portable(" ".join(arguments))
    family = FAMILY.search(entry["source"])
    suite = "llk" if Path(entry["log"]).name.startswith("llk-") else "ttnn"
    packed = {
        "arch": entry["arch"],
        "suite": suite,
        "kernel": entry["kernel"],
        "variant": entry["variant"],
        "role": entry["role"],
        "family": family.group(1) if family else Path(entry["source"]).stem,
        "source": entry["source"],
        "holdout": is_holdout(entry["source"]),
        "executed": entry["executed"],
        "programs": entry["programs"],
        "command": command,
        "files": dict(sorted(files.items())),
    }
    leftover = [t for t in (command, *contents.values()) if str(Path.home()) in t]
    if leftover:
        raise SystemExit(f"{directory}: a path is left: {leftover[0][:2000]}")
    return packed, contents


def git(metal, *arguments):
    return subprocess.run(
        ["git", "-C", str(metal), *arguments],
        check=True,
        capture_output=True,
        text=True,
    ).stdout


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=Path)
    parser.add_argument("metal", type=Path)
    parser.add_argument("sfpi", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--suite", choices=("ttnn", "llk"), action="append")
    parser.add_argument("--jobs", type=int, default=16)
    parser.add_argument("--clang", default="clang++-20")
    args = parser.parse_args()

    opener = gzip.open if args.manifest.suffix == ".gz" else open
    with opener(args.manifest, "rt", encoding="utf-8") as stream:
        manifest = json.load(stream)
    if git(args.metal, "status", "--porcelain").strip():
        raise SystemExit(f"{args.metal}: the working tree is not clean")
    revision = git(args.metal, "rev-parse", "HEAD").strip()
    tracked = set(git(args.metal, "ls-files", "--recurse-submodules").splitlines())
    groups, logs = {}, {}
    for entry in manifest:
        suite = "llk" if Path(entry["log"]).name.startswith("llk-") else "ttnn"
        if not args.suite or suite in args.suite:
            groups.setdefault((entry["arch"], suite), []).append(entry)
    for (arch, suite), entries in groups.items():
        for log in {entry["log"] for entry in entries} - logs.keys():
            logs[log] = commands_of(Path(log))

        def pack(entry):
            key = entry["kernel"], entry["variant"], entry["role"]
            arguments = logs[entry["log"]][key]
            return pack_context(
                entry, arguments, args.metal, args.sfpi, tracked, args.clang
            )

        with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
            packed = list(pool.map(pack, entries))
        packed.sort(
            key=lambda item: [item[0][k] for k in ("source", "variant", "role")]
        )
        contents = {}
        for _, texts in packed:
            contents |= texts
        document = {
            "format": FORMAT,
            "arch": arch,
            "suite": suite,
            "tt_metal": revision,
            "sfpi": "7.90.0",
            "holdout_rule": HOLDOUT_RULE,
            "contents": dict(sorted(contents.items())),
            "contexts": [context for context, _ in packed],
        }
        data = lzma.compress(
            json.dumps(document, indent=0).encode(),
            preset=9 | lzma.PRESET_EXTREME,
        )
        target = args.out / f"{arch}-{suite}.json.xz"
        target.write_bytes(data)
        print(
            f"{target.name}: {len(packed)} contexts, {len(contents)} contents, "
            f"{len(data)} bytes"
        )


if __name__ == "__main__":
    sys.exit(main())
