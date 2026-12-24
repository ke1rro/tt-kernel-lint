"""Replace the sanitizer of a TT-Metal tree made of symbolic links by the contract
monitor.

usage: install_monitor.py TREE OVERLAY_DIR
OVERLAY_DIR is an output directory of attach.py. A tree serves one architecture, since
the architectures share the headers of the compute API but not the contracts. Only links
in TREE are replaced; the files they point to stay as they are. A repeated run first
restores the links that an earlier run replaced.
"""

import re
import shutil
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent.parent
MARK = ".monitor"


def replace(target, text):
    if not target.is_symlink():
        raise SystemExit(f"{target} is not a link")
    target.unlink()
    target.write_text(text)
    target.with_name(target.name + MARK).touch()


def restore(tree, origin):
    for mark in tree.rglob("*" + MARK):
        target = mark.with_name(mark.name.removesuffix(MARK))
        target.unlink(missing_ok=True)
        target.symlink_to(origin / target.relative_to(tree))
        mark.unlink()


def main():
    tree, overlay = Path(sys.argv[1]).resolve(), Path(sys.argv[2])
    rows = [
        line.split("\t") for line in (overlay / "overlay.tsv").read_text().splitlines()
    ]
    rows = [row for row in rows if not row[0].endswith("/llk_assert.h")]
    paths = [re.fullmatch(r"(.*tt-metal)/(tt_metal/.*)", row[0]) for row in rows]
    (origin,) = {Path(path.group(1)) for path in paths}
    restore(tree, origin)
    include = tree / "tt_metal/tt-llk/tools/include"
    for name in ("api.h", "settings.h"):
        replace(
            include / "sanitizer" / name,
            (HERE / "monitor/sanitizer" / name).read_text(),
        )
    shutil.rmtree(include / "ttc", ignore_errors=True)
    shutil.copytree(HERE / "include/ttc", include / "ttc")
    for path, (_, annotated) in zip(paths, rows):
        replace(tree / path.group(2), Path(annotated).read_text())
    entry = tree / "tt_metal/hw/firmware/src/tt-1xx/trisck.cc"
    text = entry.read_text()
    call = "    run_kernel();\n"
    if text.count(call) != 1:
        raise SystemExit("trisck.cc no longer calls run_kernel() exactly once")
    replace(entry, text.replace(call, call + "    SAN_HOOK(thread_exit());\n"))


if __name__ == "__main__":
    main()
