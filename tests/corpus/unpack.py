#!/usr/bin/env python3
"""Unpack the portable corpus of TT-Metal JIT contexts and write JIT logs for it.

usage: unpack.py OUT_DIR [--metal DIR] [--sfpi DIR] [--arch wh|bh]... [--suite NAME]...
                 [--split all|development|holdout] [--part K/N] [--sfploadmacro]

A context is one compiler run: an architecture, a kernel, a variant and a thread role.
OUT_DIR receives

  manifest.json              the metadata of each context, with the path of its log
  logs/ARCH-SUITE.log        one JIT log for all selected contexts of a corpus file
  logs/ARCH-SUITE/*.log      one JIT log for each context
  capture/ARCH/              the generated files that the compile commands name

--metal defaults to $TTKL_TT_METAL_ROOT and then to the submodule of this checkout, and
--sfpi to $TTKL_SFPI_ROOT. The TT-Metal tree must have the revision of the capture.

The contexts were captured for the simulator, which does not support SFPLOADMACRO.
TT-Metal therefore defined DISABLE_SFPLOADMACRO. --sfploadmacro removes this definition
from the compile commands, so the kernels are the ones that run on a device by default.

Contracts must not be developed on the contexts with "holdout": true. HOLDOUT_RULE
selects them by the path of the kernel source, so that all variants, roles and
architectures of a kernel, and its ports to a newer API, are on the same side.
"""

import argparse
import hashlib
import json
import lzma
import os
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
FORMAT = 1
METAL, SFPI, CAPTURE = "@TT_METAL_ROOT@", "@SFPI_ROOT@", "@CAPTURE@"
HOLDOUT_RULE = (
    "the first byte of the SHA-256 of the source path, taken without the suffixes "
    "_2_0 and _metal2 of the file name, is below 51"
)
NO_SFPLOADMACRO = "-DDISABLE_SFPLOADMACRO"
TWIN_SUFFIX = re.compile(r"(_2_0|_metal2)(?=\.\w+$)")
LOG_LINE = (
    "2026-01-01 00:00:00.000 | info     |    BuildKernels |     g++ compile cmd: "
)


def is_holdout(source):
    """Whether the kernel source is reserved for validation."""
    return hashlib.sha256(TWIN_SUFFIX.sub("", source).encode()).digest()[0] < 51


def corpus_files(arches=(), suites=()):
    """Return the packed corpus files for the architectures and suites, default all."""
    names = [path.name.split(".")[0].split("-") for path in HERE.glob("*-*.json.xz")]
    return [
        HERE / f"{arch}-{suite}.json.xz"
        for arch, suite in sorted(names)
        if (not arches or arch in arches) and (not suites or suite in suites)
    ]


def load(path):
    """Read one packed corpus file. The hashes of its contents are verified."""
    document = json.loads(lzma.decompress(path.read_bytes()))
    if document["format"] != FORMAT:
        raise ValueError(f"{path}: format {document['format']}, expected {FORMAT}")
    for digest, text in document["contents"].items():
        if hashlib.sha256(text.encode()).hexdigest() != digest:
            raise ValueError(f"{path}: content {digest} is damaged")
    return document


def check_revision(metal, expected):
    """Raise ValueError if the TT-Metal tree is missing or has another revision."""
    if not (metal / "tt_metal/hw/firmware/src/tt-1xx/trisck.cc").is_file():
        raise ValueError(f"{metal}: no TT-Metal tree, use --metal or the submodule")
    if not (metal / ".git").exists():
        print(f"{metal}: no Git data, the revision is not checked", file=sys.stderr)
        return
    child = subprocess.run(
        ["git", "-C", str(metal), "rev-parse", "HEAD"], capture_output=True, text=True
    )
    if child.stdout.strip() != expected:
        found = child.stdout.strip() or child.stderr.strip()
        raise ValueError(f"{metal}: expected revision {expected}, found {found}")


def unpack(document, out, metal, sfpi, contexts, sfploadmacro=False):
    """Write the files and logs of the contexts. Returns their manifest entries."""
    arch, suite = document["arch"], document["suite"]
    capture = out / "capture" / arch
    places = ((METAL, str(metal)), (SFPI, str(sfpi)), (CAPTURE, str(capture)))

    def real(text):
        for placeholder, path in places:
            text = text.replace(placeholder, path)
        return text

    logs = out / "logs" / f"{arch}-{suite}"
    logs.mkdir(parents=True, exist_ok=True)
    entries, lines = [], []
    for context in contexts:
        for name, digest in context["files"].items():
            path = Path(real(name))
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(real(document["contents"][digest]), encoding="utf-8")
        command = real(context["command"])
        if sfploadmacro:
            command = command.replace(f" {NO_SFPLOADMACRO} ", " ")
        arguments = command.split(" ")
        Path(arguments[arguments.index("-o") + 1]).parent.mkdir(exist_ok=True)
        lines.append(f"{LOG_LINE}{command} (build.cpp:880)\n")
        log = logs / f"{context['kernel']}-{context['variant']}-{context['role']}.log"
        log.write_text(lines[-1], encoding="utf-8")
        entry = {k: v for k, v in context.items() if k not in ("command", "files")}
        entries.append(entry | {"log": str(log)})
    logs.with_suffix(".log").write_text("".join(lines), encoding="utf-8")
    return entries


def select(contexts, split, part):
    """Keep the contexts of a split, then the kernels number K of each N."""
    if split != "all":
        contexts = [c for c in contexts if c["holdout"] == (split == "holdout")]
    if part is None:
        return contexts
    index, count = part
    variants = sorted({(c["kernel"], c["variant"]) for c in contexts})
    kept = set(variants[index - 1 :: count])
    return [c for c in contexts if (c["kernel"], c["variant"]) in kept]


def parse_part(text):
    index, _, count = text.partition("/")
    if not (index.isdigit() and count.isdigit() and 1 <= int(index) <= int(count)):
        raise argparse.ArgumentTypeError(f"{text!r} is not K/N with 1 <= K <= N")
    return int(index), int(count)


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("out", type=Path)
    parser.add_argument(
        "--metal",
        type=Path,
        default=os.environ.get("TTKL_TT_METAL_ROOT") or HERE.parents[1] / "tt-metal",
    )
    parser.add_argument("--sfpi", type=Path, default=os.environ.get("TTKL_SFPI_ROOT"))
    parser.add_argument("--arch", choices=("wh", "bh"), action="append")
    parser.add_argument("--suite", action="append")
    parser.add_argument(
        "--split", choices=("all", "development", "holdout"), default="all"
    )
    parser.add_argument("--part", type=parse_part)
    parser.add_argument("--sfploadmacro", action="store_true")
    args = parser.parse_args()
    if args.sfpi is None:
        parser.error("use --sfpi or set TTKL_SFPI_ROOT")
    metal, sfpi, out = (path.resolve() for path in (args.metal, args.sfpi, args.out))
    files = corpus_files(args.arch or (), args.suite or ())
    if not files:
        parser.error("no corpus file has this architecture and suite")
    entries = []
    try:
        for path in files:
            document = load(path)
            check_revision(metal, document["tt_metal"])
            chosen = select(document["contexts"], args.split, args.part)
            entries += unpack(document, out, metal, sfpi, chosen, args.sfploadmacro)
    except (OSError, ValueError) as error:
        print(f"unpack: {error}", file=sys.stderr)
        return 2
    (out / "manifest.json").write_text(json.dumps(entries, indent=1) + "\n")
    print(f"{len(entries)} contexts in {out / 'manifest.json'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
