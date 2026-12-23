#!/usr/bin/env python3
"""Summarize the corpus runs with the LLK Sanitizer in print mode.

usage: sanitizer_summary.py OUT.json
The result of a program is one of
  unsupported  a build stops because it uses an LLK call the sanitizer does not model
  build error  another build failure
  reports      it built, ran, and the sanitizer printed at least one report
  clean        it built and finished without a report
  simulator    it stopped on something the simulator does not implement, without a
      report
  skipped      the test skips this architecture, so no kernel ran
  timeout      it did not finish within the limit of sanitize.sh
For a build that stops, the program's ordinary ELF names the unmodelled functions: every
instruction is expanded to its inline stack and compared with the hooks that Track A
lists as unsupported. The compiler error itself does not name the function."""

import bisect
import collections
import concurrent.futures
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "prototypes/simtrace"))
from attribute import KernelElf, symbolize  # noqa: E402

CORPUS = pathlib.Path("/home/user/ttkl-env/corpus")
ARCHITECTURES = {"wh": "wormhole", "bh": "blackhole"}
REPORT = re.compile(r"┌─\[ llk::san \]─\[ (\w+)")
FAILED_BUILD = re.compile(r"/kernels/([^/]+/\d+)/trisc(\d)/")


class HookIndex:
    """Finds the LLK function around a source line, and whether its hook is unsupported.

    Overloads and headers for other operand interfaces reuse names, so a name alone is
    not enough.
    """

    def __init__(self, arch):
        inventory = json.loads((ROOT / "results/A-hook-inventory.json").read_text())
        architecture = inventory["architectures"][ARCHITECTURES[arch]]
        self.starts = collections.defaultdict(list)
        for function in architecture["functions"]:
            self.starts[function["file"]].append(function["line"])
        for lines in self.starts.values():
            lines.sort()
        self.unsupported = {
            (hook["file"], hook["function_line"]): hook["function"]
            for hook in architecture["hooks"]
            if hook["class"] == "unsupported"
        }

    def lookup(self, file, line):
        name = file.replace("/home/user/ttkl-env/tt-metal/", "")
        lines = self.starts.get(name, [])
        position = bisect.bisect_right(lines, line)
        return self.unsupported.get((name, lines[position - 1])) if position else None


def reports(text):
    """Return the distinct reports as (level, message, field, API call)."""
    found = collections.Counter()
    for block in re.split(r"(?=┌─\[ llk::san \])", text)[1:]:
        lines = [line.split("TR", 1)[-1][3:] for line in block.splitlines()]
        level = REPORT.match(block).group(1)
        message = lines[1].strip("│ ")
        field = re.search(r"Mismatched field.*\n.*└── (\S.*)", block)
        check = block.partition("Failed state check")[2]
        call = re.search(r"├──┬ (\S.*)", check)
        found[
            level,
            message,
            field.group(1) if field else "",
            call.group(1) if call else "",
        ] += 1
    return found


def unsupported_in(elf_path, index):
    elf = KernelElf(pathlib.Path(elf_path))
    addresses = tuple(range(elf.address, elf.address + len(elf.text), 4))
    places = {
        (file, line)
        for stack in symbolize(str(elf_path), addresses).values()
        for _, file, line in stack
    }
    return {name for place in places if (name := index.lookup(*place))}


def examine(item):
    arch, path, index = item
    record = json.loads(path.read_text())
    text = path.with_suffix(".log").read_text(errors="replace")
    plain = CORPUS / arch / path.name
    row = {
        "arch": arch,
        "program": path.stem,
        "exit": record["exit"],
        "exit_without_sanitizer": json.loads(plain.read_text())["exit"],
    }
    found = reports(text)
    if "call to 'unsupported_operation'" in text:
        row["result"] = "unsupported"
        failed = {
            FAILED_BUILD.search(line).groups()
            for line in text.splitlines()
            if "link failure" in line and FAILED_BUILD.search(line)
        }
        names = set()
        for kernel, thread in failed:
            source = kernel.split("/")[0]  # the variant hash depends on the build mode
            pattern = f"*/kernels/{source}/*/trisc{thread}/trisc{thread}.elf"
            for elf in plain.with_suffix(".cache").glob(pattern):
                names |= unsupported_in(elf, index)
        row["unsupported_functions"] = sorted(names)
        row["failed_builds"] = sorted(
            f"{kernel} trisc{thread}" for kernel, thread in failed
        )
    elif "build failed" in text or "link failure" in text:
        row["result"] = "build error"
    elif found:
        row["result"] = "reports"
    elif "SKIPPED" in text:
        row["result"] = "skipped"
    elif "UnsupportedFunctionality" in text:
        row["result"] = "simulator"
    else:
        row["result"] = "clean" if record["exit"] == 0 else "failed"
    if record["timed_out"]:
        row["result"] = "timeout"
    row["reports"] = [[*key, count] for key, count in found.items()]
    return row


def main():
    items = []
    for arch in ARCHITECTURES:
        index = HookIndex(arch)
        paths = sorted((CORPUS / f"{arch}-sanitizer").glob("*.json"))
        items += [(arch, path, index) for path in paths]
    with concurrent.futures.ProcessPoolExecutor(24) as pool:
        rows = list(pool.map(examine, items))
    with open(sys.argv[1], "w", encoding="utf-8") as out:
        out.write("[\n" + ",\n".join(json.dumps(row) for row in rows) + "\n]\n")
    for arch in ARCHITECTURES:
        for suite in ("ttnn", "llk"):
            part = [
                row
                for row in rows
                if row["arch"] == arch and row["program"].startswith(suite)
            ]
            print(
                arch,
                suite,
                len(part),
                dict(collections.Counter(row["result"] for row in part)),
            )
        blocked = collections.Counter(
            name
            for row in rows
            if row["arch"] == arch
            for name in row.get("unsupported_functions", ())
        )
        unnamed = sum(
            row["result"] == "unsupported" and not row["unsupported_functions"]
            for row in rows
            if row["arch"] == arch
        )
        print("  unnamed", unnamed, "top", blocked.most_common(12))
        kinds = collections.Counter(
            tuple(report[:4])
            for row in rows
            if row["arch"] == arch
            for report in row["reports"]
        )
        for kind, count in kinds.most_common():
            print("  programs", count, *kind)


if __name__ == "__main__":
    main()
