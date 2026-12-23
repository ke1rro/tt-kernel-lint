"""Run the static contract backend over the captured corpus.

usage: corpus_eval.py OUT.jsonl {wh,bh} [--suite ttnn|llk] [--jobs N] [--uvc-arg ARG]...

Reads ../corpus/manifest.json and analyzes every context of the architecture and suite
once. Each output line holds the
manifest identity of a context and either the analysis or the error text.
"""

import argparse
import collections
import concurrent.futures
import json
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
OVERLAYS = {"wh": "wormhole", "bh": "blackhole"}
ENVIRONMENT = Path("/home/user/ttkl-env")


def analyze(uvc, log, role, extra):
    includes = [f"-I{HERE / name}" for name in ("lowering", "include")]
    command = [uvc, "--jit-log", log, "--role", role, *includes, *extra]
    child = subprocess.run(command, capture_output=True, text=True)
    results = [json.loads(line) for line in child.stdout.splitlines()]
    return {
        (result["kernel"], result["variant"]): result for result in results
    }, child.stderr.strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    parser.add_argument("target", choices=OVERLAYS)
    parser.add_argument("--suite", choices=("ttnn", "llk"), default="ttnn")
    parser.add_argument(
        "--as-published",
        action="store_true",
        help="use the hooks of the library without repairs",
    )
    parser.add_argument("--jobs", type=int, default=16)
    parser.add_argument("--limit", type=int, default=0)
    parser.add_argument("--uvc", default=ENVIRONMENT / "uv-build/uvc")
    parser.add_argument("--uvc-arg", action="append", default=[])
    args = parser.parse_args()

    manifest = json.loads((HERE.parent / "corpus/manifest.json").read_text())
    groups = collections.defaultdict(list)
    for entry in manifest:
        is_llk = Path(entry["log"]).name.startswith("llk-")
        if entry["arch"] == args.target and is_llk == (args.suite == "llk"):
            groups[entry["log"], entry["role"]].append(entry)
    selected = sorted(groups)[: args.limit or None]
    headers = "overlay-published" if args.as_published else "overlay-run"
    extra = [
        f"--overlay={ENVIRONMENT / headers / OVERLAYS[args.target] / 'overlay.tsv'}",
        *args.uvc_arg,
    ]
    totals = collections.Counter()
    with args.out.open("w") as out, concurrent.futures.ThreadPoolExecutor(
        args.jobs
    ) as pool:
        futures = {
            pool.submit(analyze, args.uvc, log, role, extra): (log, role)
            for log, role in selected
        }
        for future in concurrent.futures.as_completed(futures):
            results, errors = future.result()
            for entry in groups[futures[future]]:
                row = {
                    key: entry[key]
                    for key in (
                        "arch",
                        "kernel",
                        "variant",
                        "role",
                        "source",
                        "executed",
                    )
                }
                result = results.get((entry["kernel"], entry["variant"]))
                row |= {"result": result} if result else {"error": errors[-1500:]}
                verdicts = (
                    {site["verdict"] for site in result["sites"]}
                    if result
                    else {"error"}
                )
                worst = next(
                    (
                        v
                        for v in (
                            "error",
                            "violated-on-all-states",
                            "violated-on-some-states",
                        )
                        if v in verdicts
                    ),
                    None,
                )
                totals[
                    worst
                    or (
                        "violated-in-last-iteration"
                        if "violated-in-last-iteration" in verdicts
                        else "undecided" if verdicts else "clean"
                    )
                ] += 1
                out.write(json.dumps(row) + "\n")
    print(json.dumps(totals))


if __name__ == "__main__":
    sys.exit(main())
