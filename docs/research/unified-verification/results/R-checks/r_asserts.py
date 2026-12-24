"""Count the assertions that survive lowering in a kernel that asserts `false`.

usage: r_asserts.py [--uvc PATH] [--prototype DIR] [--out FILE]

The kernel body holds ASSERTIONS assertions that can never hold. Every thread must
report at least that many violated assertion sites.
"""

import argparse
import json
import os
import subprocess
import tempfile
from pathlib import Path

from r_build import PROTOTYPE
from r_kernels import ENVIRONMENT, ROOT, SFPI, kernel, load

ASSERTIONS = 3


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--uvc", type=Path, default=ENVIRONMENT / "uv-build/uvc")
    parser.add_argument("--prototype", type=Path, default=PROTOTYPE)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    os.environ["TTKL_SFPI_ROOT"] = str(SFPI)
    probe, results = load(ROOT / "docs/probe.py"), {}
    text = kernel("", (1, 1), 'LLK_ASSERT(false, "never holds"); ' * ASSERTIONS, 1)
    command = [args.uvc, f"--overlay={ENVIRONMENT / 'overlay/wormhole/overlay.tsv'}"]
    command += [f"-I{args.prototype / name}" for name in ("lowering", "include")]
    with tempfile.TemporaryDirectory(dir=ENVIRONMENT / "tmp/review") as directory:
        log = probe.fixture(ROOT, Path(directory) / "asserts", text)
        for role in ("unpack", "math", "pack"):
            child = subprocess.run(
                [*command, "--role", role, "--all-sites", "--jit-log", log],
                capture_output=True,
                text=True,
                check=True,
            )
            sites = json.loads(child.stdout)["sites"]
            found = [site for site in sites if site["kind"] == "assert"]
            violated = sum(s["verdict"].startswith("violated") for s in found)
            files = sorted({s["stack"][0].split("@")[1].split(":")[0] for s in found})
            results[role] = {
                "written_in_kernel": ASSERTIONS,
                "violated": violated,
                "lowered_from": files,
            }
            print(role, json.dumps(results[role]))
    if args.out:
        args.out.write_text(json.dumps(results, indent=1) + "\n")


if __name__ == "__main__":
    main()
