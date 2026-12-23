"""Compare the static backend, the monitor, the LLK Sanitizer, the current checker and
the simulator, thread by thread.

usage: join.py CAMPAIGN_DIR OUT.json [--jobs N]
CAMPAIGN_DIR is the output of run_campaigns.sh with the modes off, monitor and
sanitizer. The static tools analyse the
compile commands and generated files that the simulator run used. The current checker
supports Wormhole only.
"""

import argparse
import collections
import json
import re
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from evaluate import load, run_contract, run_current  # noqa: E402

ENV = Path("/home/user/ttkl-env")
OVERLAY = {"wh": "wormhole", "bh": "blackhole"}
THREADS = ("unpack", "math", "pack")
TOOLS = ("static", "monitor", "sanitizer", "checker")
REPORT = re.compile(r"TR(\d): \u250c\u2500\[ llk::san \]\u2500\[ error")


def outcome(entries):
    """Reduce the schedules of an uninstrumented run to one word."""
    if any("abort" in entry for entry in entries.values()):
        return "rejected"
    if any(not entry["done"] for entry in entries.values()):
        return "hang"
    if (
        len(
            {
                json.dumps([entry["received"], entry["tiles"]])
                for entry in entries.values()
            }
        )
        > 1
    ):
        return "timing-dependent"
    return "stable"


def static_verdict(sites):
    contract = [site for site in sites if site["clause"] != "assertion"]
    if any(site["verdict"].startswith("violated") for site in contract):
        return "violated"
    return "undecided" if contract else "ok"


def monitor_verdict(entries, thread):
    logs = [
        entry["monitor"][thread] for entry in entries.values() if "monitor" in entry
    ]
    if any(log["count"] for log in logs):
        return "violated"
    return "undecided" if any(log["undecided"] for log in logs) else "ok"


def checker_verdict(result):
    counts = list(result["counts"].values())
    if counts[0] or counts[1]:
        return "violated"
    return "undecided" if counts[2] else "ok"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("campaign", type=Path)
    parser.add_argument("output")
    parser.add_argument("--jobs", type=int, default=32)
    args = parser.parse_args()
    rows, futures = [], {}
    with ThreadPoolExecutor(args.jobs) as pool:
        for suite in ("lifecycle", "windows"):
            labels = load(HERE.parent / f"cases/{suite}.py").LABELS
            for target, architecture in OVERLAY.items():
                modes = {
                    mode: json.loads(
                        (args.campaign / f"{suite}-{target}-{mode}.json").read_text()
                    )["cases"]
                    for mode in ("off", "monitor", "sanitizer")
                }
                overlay = (
                    f"--overlay={ENV / 'overlay-run' / architecture / 'overlay.tsv'}"
                )
                for name in labels:
                    log = args.campaign / f"{suite}-{target}-off" / f"{name}.log"
                    printed = collections.Counter(
                        THREADS[int(thread)]
                        for thread in REPORT.findall(
                            "\n".join(modes["sanitizer"][name]["sanitizer"])
                        )
                    )
                    aborted = [
                        e["abort"]
                        for e in modes["sanitizer"][name]["schedules"].values()
                        if "abort" in e
                    ]
                    is_built = not any(
                        "Failed to generate binaries" in text for text in aborted
                    )
                    for thread in THREADS:
                        row = {
                            "suite": suite,
                            "target": target,
                            "case": name,
                            "thread": thread,
                        }
                        row["label"] = labels[name].get(thread, "ok")
                        row["device"] = outcome(modes["off"][name]["schedules"])
                        row["monitor"] = monitor_verdict(
                            modes["monitor"][name]["schedules"], thread
                        )
                        row["sanitizer"] = (
                            ("violated" if printed[thread] else "ok")
                            if is_built
                            else "build failure"
                        )
                        rows.append(row)
                        extra = [overlay, f"--kernel={name}"]
                        static = pool.submit(
                            run_contract, ENV / "uv-build/uvc", log, thread, extra
                        )
                        checker = (
                            pool.submit(run_current, log, thread)
                            if target == "wh"
                            else None
                        )
                        futures[len(rows) - 1] = static, checker
        for position, (static, checker) in futures.items():
            result = static.result()
            row = rows[position]
            row["static"] = (
                "failure" if "error" in result else static_verdict(result["sites"])
            )
            row["static_detail"] = result.get("error") or [
                site for site in result["sites"] if site["clause"] != "assertion"
            ]
            row["checker"] = (
                checker_verdict(checker.result()) if checker else "unsupported"
            )
    summary = {}
    for suite in ("lifecycle", "windows"):
        for target in OVERLAY:
            for tool in TOOLS:
                counts = collections.Counter()
                for row in rows:
                    if (row["suite"], row["target"]) == (suite, target):
                        counts[f"{row['label']}->{row[tool]}"] += 1
                summary[f"{suite}/{target}/{tool}"] = dict(sorted(counts.items()))
    Path(args.output).write_text(
        json.dumps({"summary": summary, "rows": rows}, indent=1) + "\n"
    )
    for key, counts in summary.items():
        print(f"{key:28} {counts}")
    for row in rows:
        if row["static"] != row["monitor"] or row["static"] != row["label"]:
            print(
                {
                    key: row[key]
                    for key in (
                        "suite",
                        "target",
                        "case",
                        "thread",
                        "label",
                        "device",
                        *TOOLS,
                    )
                }
            )


if __name__ == "__main__":
    main()
