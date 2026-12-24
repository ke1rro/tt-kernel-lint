#!/usr/bin/env python3
"""Rebuild captured TRISC contexts from their logged compile and link commands.

usage: rebuild.py identity MANIFEST.json OUT.jsonl
       rebuild.py contracts MANIFEST.json OUT.jsonl
       rebuild.py cost MANIFEST.json OUT.jsonl [MODE...]
identity  builds one variant of every kernel source twice, from the pinned headers and
          from a copy without any sanitizer text, and compares all loaded sections.
contracts does the same with the trees that hold the contracts and the monitor of
          ../contract, without the define that enables them.
cost      times compile and link for a few kernels in each build mode, one at a time.
          Times come from measure.cpp (fenced steady_clock around fork and wait4).
The pinned tree is never modified. Builds use their own folder under BUILD.
"""

import concurrent.futures
import hashlib
import json
import pathlib
import re
import shutil
import statistics
import struct
import subprocess
import sys

ENV = pathlib.Path("/home/user/ttkl-env")
METAL = ENV / "tt-metal/tt_metal"
OVERLAY = ENV / "no-sanitizer-text/tt_metal"
BUILD = ENV / "rebuild"
MEASURE = str(ENV / "bin/measure")
FIRMWARE = {
    arch: next((ENV / f"runs/try/{arch}-matmul.cache").glob("tt-metal-cache*/firmware"))
    for arch in ("wh", "bh")
}
ROLES = {"unpack": 0, "math": 1, "pack": 2}
MODES = {
    "off": "",
    "print": "-print",
    "sanitizer": "-print-sanitizer",
    "monitor": "-monitor",
}
CONTRACTS = {
    "wh": ENV / "metal-ttc-wormhole/tt_metal",
    "bh": ENV / "metal-ttc-blackhole/tt_metal",
}
COST_PROGRAMS = ("ttnn-add_none", "ttnn-matmul", "ttnn-sum_w", "ttnn-conv2d")
REPETITIONS = 5
SHF_ALLOC = 2
MACROS = ("SAN_HOOK", "LLK_SAN_FUNCTION", "LLK_SAN_SILENT_ZONE")
SHT_NOBITS = 8


def commands(log, kernel, variant, thread):
    """Return the compile and the link command of one context."""
    mark = f"/kernels/{kernel}/{variant}/trisc{thread}/"
    compile_command = link_command = None
    for line in open(log, encoding="utf-8", errors="replace"):
        if mark not in line:
            continue
        text = re.sub(r" \(build\.cpp:\d+\)\s*$", "", line)
        if "g++ compile cmd: " in text:
            compile_command = text.split("g++ compile cmd: ", 1)[1]
        elif "g++ link cmd: " in text:
            link_command = text.split("&& ", 1)[1]
    return compile_command, link_command


def fingerprint(variant_folder):
    """Identify a kernel variant across build modes, whose variant hashes differ."""
    digest = hashlib.sha256()
    for path in sorted(pathlib.Path(variant_folder).iterdir()):
        if path.is_file():
            digest.update(path.name.encode() + b"\0" + path.read_bytes() + b"\0")
    return digest.hexdigest()[:16]


def same_variant(log, kernel, wanted):
    """Return the variant hash that has the wanted fingerprint in another run."""
    folders = pathlib.Path(str(log)[:-4] + ".cache").glob(f"*/kernels/{kernel}/*")
    return next(folder.name for folder in folders if fingerprint(folder) == wanted)


def loaded_sections(path):
    """Return {name: (size, digest)} of the sections that occupy device memory."""
    data = path.read_bytes()
    (table,) = struct.unpack_from("<I", data, 32)
    size, count, names = struct.unpack_from("<HHH", data, 46)
    sections = [
        struct.unpack_from("<10I", data, table + size * i) for i in range(count)
    ]
    strings, result = sections[names][4], {}
    for name, kind, flags, _, offset, length, *_ in sections:
        if flags & SHF_ALLOC and length:
            start = strings + name
            label = data[start : data.index(b"\0", start)].decode()
            body = b"" if kind == SHT_NOBITS else data[offset : offset + length]
            result[label] = (length, hashlib.sha256(body).hexdigest())
    return result


def build(entry, log, folder, tree=METAL):
    """Compile and link one context with the headers of a tree.

    Return the ELF path and both measurements.
    """
    thread = ROLES[entry["role"]]
    compile_command, link_command = commands(
        log, entry["kernel"], entry["variant"], thread
    )
    output = re.search(r" -o (\S+)/trisc\d/(\S+)\.o ", compile_command)
    original, stem = pathlib.Path(output.group(1)), output.group(2)
    shutil.rmtree(folder, ignore_errors=True)
    shutil.copytree(original, folder, ignore=shutil.ignore_patterns("trisc?"))
    work = folder / f"trisc{thread}"
    work.mkdir()
    firmware = str(FIRMWARE[entry["arch"]])
    times = {}
    for step, command in (("compile", compile_command), ("link", link_command)):
        command = command.replace(str(original), str(folder)).replace(stem, "kernel")
        command = re.sub(r"[^\s=]+/firmware/(?=trisc\d/)", firmware + "/", command)
        command = re.sub(r" -o \S+\.elf", f" -o {work}/kernel.elf", command)
        command = command.replace(f"{METAL}/", f"{tree}/")
        # The JIT compiler passes arguments without a shell, so quotes belong to them.
        command = command.replace('"', '\\"')
        script = work / f"{step}.sh"
        script.write_text(f"cd {work} && exec {command.strip()}\n")
        result = subprocess.run(
            [MEASURE, str(work / f"{step}.log"), "/bin/sh", str(script)],
            capture_output=True,
            text=True,
            check=True,
        )
        times[step] = json.loads(result.stdout)
        if times[step]["exit"] != 0:
            raise RuntimeError(f"{script}: {(work / f'{step}.log').read_text()[-800:]}")
    return work / "kernel.elf", times


def remove_calls(text, name):
    """Remove every use of a function-like macro, keeping line breaks."""
    position = 0
    while True:
        match = re.compile(rf"\b{name}\(").search(text, position)
        if not match:
            return text
        depth, end = 1, match.end()
        while depth:
            depth += {"(": 1, ")": -1}.get(text[end], 0)
            end += 1
        if text[end : end + 1] == ";":
            end += 1
        blank = "\n" * text.count("\n", match.start(), end)
        text = text[: match.start()] + blank + text[end:]
        position = match.start()


def make_overlay():
    shutil.rmtree(OVERLAY.parent, ignore_errors=True)
    for part in ("hw", "tt-llk", "hostdevcommon", "api"):
        shutil.copytree(METAL / part, OVERLAY / part, symlinks=True)
    edited = removed = 0
    for path in OVERLAY.rglob("*"):
        if path.suffix not in (".h", ".cc", ".hpp", ".inl") or not path.is_file():
            continue
        if "sanitizer" in path.parts or path.is_symlink():
            continue
        text = path.read_text(errors="surrogateescape")
        if not re.search(r"SAN_HOOK|LLK_SAN_|sanitizer/", text):
            continue
        clean = text
        for name in MACROS:
            removed += len(re.findall(rf"\b{name}\(", clean))
            clean = remove_calls(clean, name)
        clean = re.sub(r'#include "sanitizer/[^"]*"', "", clean)
        path.write_text(clean, errors="surrogateescape")
        edited += 1
    print(f"overlay: {removed} macro uses removed from {edited} files")


def dependencies(work, tree, text):
    """Headers of a build that contain a text. The build must have used the tree."""
    names = " ".join(path.read_text() for path in work.glob("*.d")).split()
    paths = {name for name in names if name.startswith("/") and name[-1] != ":"}
    if not any(name.startswith(f"{tree}/") for name in paths):
        raise RuntimeError(f"the build did not use {tree}")
    return sorted(
        name for name in paths if text in pathlib.Path(name).read_text(errors="replace")
    )


def jit_sections(entry, log):
    """Loaded sections of the ELF that the JIT compiler had built for a context."""
    thread = f"trisc{ROLES[entry['role']]}"
    pattern = f"*/kernels/{entry['kernel']}/{entry['variant']}/{thread}/{thread}.elf"
    return loaded_sections(next(pathlib.Path(f"{str(log)[:-4]}.cache").glob(pattern)))


def check_identity(index, entry, trees, count_text):
    row = {key: entry[key] for key in ("arch", "kernel", "variant", "role", "source")}
    folder = BUILD / f"identity-{index}"
    try:
        pinned, _ = build(entry, entry["log"], folder / "pinned")
        tree = trees[entry["arch"]]
        clean, _ = build(entry, entry["log"], folder / "clean", tree)
        row["headers_with_hooks"] = len(dependencies(clean.parent, tree, count_text))
        left, right = loaded_sections(pinned), loaded_sections(clean)
        row["equals_jit_binary"] = left == jit_sections(entry, entry["log"])
        row.update(
            identical=left == right, bytes=sum(size for size, _ in left.values())
        )
        row["different_sections"] = [
            name
            for name in left.keys() | right.keys()
            if left.get(name) != right.get(name)
        ]
    except RuntimeError as error:
        row.update(identical=None, error=str(error)[:600])
    shutil.rmtree(folder, ignore_errors=True)
    return row


def compare(manifest, trees, count_text):
    chosen = {}
    for entry in manifest:
        chosen.setdefault((entry["arch"], entry["source"], entry["role"]), entry)
    with concurrent.futures.ThreadPoolExecutor(22) as pool:
        futures = [
            pool.submit(check_identity, index, entry, trees, count_text)
            for index, entry in enumerate(chosen.values())
        ]
        rows = [future.result() for future in futures]
    for arch in ("wh", "bh"):
        part = [row for row in rows if row["arch"] == arch]
        same = sum(row["identical"] is True for row in part)
        failed = sum(row["identical"] is None for row in part)
        print(
            f"{arch}: {len(part)} contexts, {same} identical, {failed} failed to build"
        )
    return rows


def identity(manifest):
    make_overlay()
    return compare(manifest, dict.fromkeys(CONTRACTS, OVERLAY), "SAN_HOOK(")


def contracts(manifest):
    return compare(manifest, CONTRACTS, "LLK_CONTRACT(")


def cost(manifest, modes):
    rows = []
    for entry in manifest:
        program = next(
            (name for name in COST_PROGRAMS if name in entry["programs"]), None
        )
        if entry["arch"] != "wh" or program is None:
            continue
        folders = (ENV / f"corpus/wh/{program}.cache").glob(
            f"*/kernels/{entry['kernel']}/{entry['variant']}"
        )
        wanted = fingerprint(next(folders))
        for repetition in range(REPETITIONS):
            for mode in modes:
                log = ENV / f"corpus/wh{MODES[mode]}/{program}.log"
                variant = same_variant(log, entry["kernel"], wanted)
                context = {**entry, "variant": variant}
                elf, times = build(context, log, BUILD / "cost")
                sizes = {k: v[0] for k, v in loaded_sections(elf).items()}
                jit_sizes = {k: v[0] for k, v in jit_sections(context, log).items()}
                rows.append(
                    {
                        "program": program,
                        "kernel": entry["kernel"],
                        "role": entry["role"],
                        "mode": mode,
                        "repetition": repetition,
                        "compile_seconds": times["compile"]["seconds"],
                        "link_seconds": times["link"]["seconds"],
                        "compile_max_rss_kib": times["compile"]["max_rss_kib"],
                        "sections": sizes,
                        "sizes_equal_jit_binary": sizes == jit_sizes,
                    }
                )
    for role in ROLES:
        for mode in modes:
            part = [row for row in rows if (row["role"], row["mode"]) == (role, mode)]
            total = [row["compile_seconds"] + row["link_seconds"] for row in part]
            print(
                f"{role:7}{mode:20} n={len(part)} "
                f"median {statistics.median(total):.3f} s "
                f"min {min(total):.3f} max {max(total):.3f}"
            )
    return rows


def main():
    manifest = json.load(open(sys.argv[2], encoding="utf-8"))
    if sys.argv[1] == "cost":
        rows = cost(manifest, sys.argv[4:] or list(MODES))
    else:
        rows = {"identity": identity, "contracts": contracts}[sys.argv[1]](manifest)
    with open(sys.argv[3], "w", encoding="utf-8") as out:
        for row in rows:
            out.write(json.dumps(row) + "\n")


if __name__ == "__main__":
    main()
