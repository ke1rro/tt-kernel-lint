"""Compare the static verdicts on cases/registers.py with the outputs observed on a
simulator or a card.

usage: registers_join.py OUT.json {wh,bh,card} OFF.json KEPT_DIR [MONITOR.json]

KEPT_DIR holds the JIT logs of the campaign that wrote OFF.json. The observed outcome of
NAME_once is "wrong" if a launch
aborted or its tiles differ from the tiles of NAME_each, which initializes each
operation right before it runs.
"""

import json
import os
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parents[1]
ENVIRONMENT = Path("/home/user/ttkl-env")
OVERLAYS = {"wh": "wormhole", "bh": "blackhole", "card": "blackhole"}


def analyze(target, log, kernel):
    overlay = ENVIRONMENT / "overlay-run" / OVERLAYS[target] / "overlay.tsv"
    includes = [f"-I{HERE / name}" for name in ("lowering", "include")]
    command = [
        ENVIRONMENT / "uv-build/uvc",
        "--jit-log",
        log,
        "--role",
        "math",
        f"--overlay={overlay}",
        *includes,
    ]
    environment = os.environ | {"TTKL_SFPI_ROOT": str(ENVIRONMENT / "sfpi-7.90.0/sfpi")}
    child = subprocess.run(command, capture_output=True, text=True, env=environment)
    if child.returncode != 0:
        raise SystemExit(f"{log}: {child.stderr[-400:]}")
    results = [json.loads(line) for line in child.stdout.splitlines()]
    (sites,) = [r["sites"] for r in results if r["kernel"] == kernel]
    return sites


def outcome(case, reference):
    schedules = case["schedules"].values()
    if any("abort" in launch for launch in schedules):
        return "abort"
    return (
        "ok"
        if [s.get("tiles") for s in schedules]
        == [s.get("tiles") for s in reference["schedules"].values()]
        else "wrong"
    )


def main():
    out, target, observed, kept = (
        Path(sys.argv[1]),
        sys.argv[2],
        json.loads(Path(sys.argv[3]).read_text()),
        Path(sys.argv[4]),
    )
    monitored = (
        json.loads(Path(sys.argv[5]).read_text())["cases"] if len(sys.argv) > 5 else {}
    )
    rows = {}
    for name, case in sorted(observed["cases"].items()):
        sites = analyze(target, kept / f"{name}.log", name)
        failed = sorted(
            {
                f"{s['kind']} {s['clause']}:{s['slot']}"
                for s in sites
                if s["verdict"].startswith("violated")
            }
        )
        row = {
            "observed": outcome(
                case, observed["cases"][name.rsplit("_", 1)[0] + "_each"]
            ),
            "static": "violated" if failed else "clean",
            "failed": failed,
            "undecided": sorted(
                {
                    f"{s['clause']}:{s['slot']}"
                    for s in sites
                    if s["verdict"] == "undecided"
                }
            ),
        }
        if name in monitored:
            launches = [
                s["monitor"]["math"]
                for s in monitored[name]["schedules"].values()
                if "monitor" in s
            ]
            row["monitor"] = sorted(
                {f"{r['clause']}:{r['slot']}" for m in launches for r in m["reports"]}
            )
        rows[name] = row
        print(
            f"{target} {name:26} observed={row['observed']:6} "
            f"static={row['static']:9} {failed} {row.get('monitor', '')}"
        )
    out.write_text(json.dumps({"target": target, "cases": rows}, indent=1) + "\n")


if __name__ == "__main__":
    main()
