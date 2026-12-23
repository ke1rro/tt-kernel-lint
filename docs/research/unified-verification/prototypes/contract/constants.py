"""Derive which programmable SFPU constants each compute API function writes and reads.

usage: constants.py OUT.json {wh,bh} [--jobs N]

Runs the footprint extraction over the MATH contexts of the corpus. Accesses are
attributed to the outermost frame in the
compute API headers. An operation is the API name without "_init", so an init and its
execute function share one entry.
"""

import argparse
import collections
import concurrent.futures
import json
import re
import subprocess
import sys
from pathlib import Path

from corpus_eval import ENVIRONMENT, HERE, OVERLAYS

API = Path("tt_metal/hw/inc/api/compute")


def api_functions():
    names = set()
    for header in (ENVIRONMENT / "tt-metal" / API).rglob("*.h"):
        names |= set(
            re.findall(
                r"^\s*(?:ALWI|inline)\b[^;{}()]*?\b(\w+)\s*\(",
                header.read_text(),
                re.MULTILINE,
            )
        )
    return names


def footprint(log, extra):
    includes = [f"-I{HERE / name}" for name in ("lowering", "include")]
    command = [
        ENVIRONMENT / "uv-build/uvc",
        "--jit-log",
        log,
        "--role",
        "math",
        "--footprint",
        *includes,
        *extra,
    ]
    child = subprocess.run(command, capture_output=True, text=True)
    return [
        json.loads(line) for line in child.stdout.splitlines()
    ], child.stderr.strip()[-300:]


def frame_name(frame):
    return re.sub(r"<.*", "", frame.split("@")[0]).split("::")[-1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    parser.add_argument("target", choices=OVERLAYS)
    parser.add_argument("--jobs", type=int, default=24)
    args = parser.parse_args()
    manifest = json.loads((HERE.parent / "corpus/manifest.json").read_text())
    logs = sorted(
        {e["log"] for e in manifest if e["arch"] == args.target and e["role"] == "math"}
    )
    extra = [
        "--overlay="
        f"{ENVIRONMENT / 'overlay-run' / OVERLAYS[args.target] / 'overlay.tsv'}"
    ]
    known = api_functions()
    accesses = collections.defaultdict(lambda: collections.defaultdict(set))
    spaces = collections.defaultdict(collections.Counter)
    contexts, errors, outside = 0, 0, collections.Counter()
    unresolved = collections.defaultdict(set)
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for results, error in pool.map(lambda log: footprint(log, extra), logs):
            errors += bool(error)
            for result in results:
                contexts += 1
                for write in result["writes"]:
                    kind = {"sfpu-config": "writes", "sfpu-constant-read": "reads"}.get(
                        write["space"]
                    )
                    names = [frame_name(frame) for frame in write["stack"]]
                    api = next(
                        (name for name in reversed(names) if name in known), None
                    )
                    if api is not None:
                        if write["space"] == "unresolved":
                            unresolved[api].add(write["stack"][0])
                        length = (
                            write.get("value")
                            if write["space"].startswith("replay")
                            else None
                        )
                        spaces[api][write["space"], write.get("address"), length] += 1
                    if kind is None:
                        continue
                    if api is None:
                        outside[kind, names[-3] if len(names) > 2 else names[0]] += 1
                        continue
                    accesses[api][kind].add(write.get("address"))
    table = {
        name: {kind: sorted(map(str, value)) for kind, value in kinds.items()}
        for name, kinds in sorted(accesses.items())
    }
    writes = {
        name: [[*key, count] for key, count in sorted(found.items(), key=str)]
        for name, found in sorted(spaces.items())
    }
    args.out.write_text(
        json.dumps(
            {
                "contexts": contexts,
                "errors": errors,
                "functions": table,
                "accesses": writes,
                "unresolved": {
                    name: sorted(sites) for name, sites in unresolved.items()
                },
                "outside_api": [[*key, count] for key, count in outside.most_common()],
            },
            indent=1,
        )
        + "\n"
    )
    print(
        args.target,
        contexts,
        "contexts",
        errors,
        "logs with errors",
        len(table),
        "functions",
    )


if __name__ == "__main__":
    sys.exit(main())
