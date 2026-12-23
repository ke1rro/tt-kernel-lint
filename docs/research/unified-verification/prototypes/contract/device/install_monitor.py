"""Replace the sanitizer of a TT-Metal tree made of symbolic links by the contract
monitor.

usage: install_monitor.py TREE OVERLAY_DIR...
OVERLAY_DIR is an output directory of attach.py. Only links in TREE are replaced; the
files they point to stay as they are.
"""

import re
import shutil
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent.parent


def replace(target, text):
    if (
        not target.is_symlink()
        and target.exists()
        and not target.with_suffix(".monitor").exists()
    ):
        raise SystemExit(f"{target} is not a link")
    target.unlink(missing_ok=True)
    target.write_text(text)
    target.with_suffix(".monitor").touch()


def main():
    tree = Path(sys.argv[1]).resolve()
    include = tree / "tt_metal/tt-llk/tools/include"
    for name in ("api.h", "settings.h"):
        replace(
            include / "sanitizer" / name,
            (HERE / "monitor/sanitizer" / name).read_text(),
        )
    shutil.copytree(HERE / "include/ttc", include / "ttc", dirs_exist_ok=True)
    for overlay in sys.argv[2:]:
        for line in (Path(overlay) / "overlay.tsv").read_text().splitlines():
            original, annotated = line.split("\t")
            relative = re.search(r"tt-metal/(tt_metal/.*)", original).group(1)
            replace(tree / relative, Path(annotated).read_text())
    entry = tree / "tt_metal/hw/firmware/src/tt-1xx/trisck.cc"
    text = entry.read_text()
    call = "    run_kernel();\n"
    if "thread_exit" not in text:
        if text.count(call) != 1:
            raise SystemExit("trisck.cc no longer calls run_kernel() exactly once")
        text = text.replace(call, call + "    SAN_HOOK(thread_exit());\n")
    replace(entry, text)


if __name__ == "__main__":
    main()
