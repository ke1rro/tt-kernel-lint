#!/usr/bin/env python3
"""Run the final campaign in batches, and continue it after an interruption.

usage: campaign.py OUT --build DIR --corpus DIR [--jobs N] [--only PATTERN]...

BUILD holds tt-contract-check and tests/ttkl_contract_fuzz. CORPUS holds the manifests
ttnn/manifest.json and llk/manifest.json. The seeds are fixed in batches(), and
docs/development/production-readiness/FUZZING_AND_ADVERSARIAL_VALIDATION.md says why.

OUT/campaign.json records the revision, the hashes of both programs and the exit status
of every finished batch. The same command continues with the batches that are missing.
It refuses to mix revisions or programs, and a work tree with changes. OUT/NAME.log and
OUT/NAME.json hold the output of a batch. --only selects batches by name, as in
"kernels-*". OUT/summary.txt adds up the finished batches and names the missing ones.

The exit status is 0 if every selected batch finished, 1 if one did not, and 2 if the
campaign cannot start. It does not judge the answers. The summary has them.
"""

import argparse
import collections
import fnmatch
import hashlib
import json
import os
import subprocess
import sys
import time
from pathlib import Path

import fuzz

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
BATCH_SECONDS = 3600
BUDGET_ENDED = 3


def batches(out, build, corpus, jobs):
    """Return the command of each batch by name, in the order in which they run."""
    tool = "--executable", build / "tt-contract-check", "--jobs", jobs
    budget = "--budget", BATCH_SECONDS
    result = {
        "regressions": [HERE / "fuzz.py", *tool, "--regressions", "--seeds=1-1"],
    }
    for name, script, options in (
        ("formats-source-wh", "source_formats.py", ("--arch", "wh")),
        ("formats-source-bh", "source_formats.py", ("--arch", "bh")),
        ("formats-copy", "copy_formats.py", ()),
    ):
        output = "--out", out / f"{name}.json"
        result[name] = [HERE / script, *tool, *options, *output]
    for first in range(8_600_000, 8_700_000, 25_000):
        solver = build / "tests" / "ttkl_contract_fuzz"
        seeds = f"--first={first}", "--seeds=25000"
        result[f"solver-{first}"] = [solver, *seeds, f"--jobs={jobs}"]
    for split in ("development", "holdout"):
        name = f"mutants-{split}"
        manifest = corpus / "ttnn" / "manifest.json"
        options = "--split", split, "--seed", 1, "--limit", 40
        script = HERE / "mutate.py"
        result[name] = [script, manifest, out / f"{name}.json", *tool, *options]
    for kind, script, seeds in (
        ("relations", "relations.py", range(301, 401, 20)),
        ("kernels", "fuzz.py", range(4001, 6001, 50)),
    ):
        for first in seeds:
            name = f"{kind}-{first}"
            options = "--seeds", f"{first}-{first + seeds.step - 1}", *budget
            output = "--out", out / f"{name}.json"
            result[name] = [HERE / script, *tool, *options, *output]
    for suite in ("ttnn", "llk"):
        name = f"corpus-{suite}"
        manifest = corpus / suite / "manifest.json"
        script = ROOT / "tests" / "contract" / "run_corpus.py"
        result[name] = [script, manifest, out / f"{name}.jsonl", *tool]
        result[name] += ["--backend", "contract"]
    return {name: runnable(command) for name, command in result.items()}


def runnable(command):
    interpreter = [sys.executable] if Path(command[0]).suffix == ".py" else []
    return interpreter + [str(part) for part in command]


def git(*arguments):
    return subprocess.run(
        ["git", "-C", ROOT, *arguments], check=True, capture_output=True, text=True
    ).stdout.strip()


def identity(build):
    """Return what the results of a campaign depend on."""
    programs = build / "tt-contract-check", build / "tests" / "ttkl_contract_fuzz"
    hashes = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in programs}
    return {"revision": git("rev-parse", "HEAD"), "programs": hashes}


def is_finished(entry):
    """Whether a batch came to its end. A signal gives a negative exit status."""
    return entry is not None and 0 <= entry["exit"] != BUDGET_ENDED


def save(path, state):
    """Replace the state in one step, so that an interruption leaves a whole file."""
    new = path.with_suffix(".new")
    new.write_text(json.dumps(state, indent=1) + "\n")
    os.replace(new, path)


def run(commands, state, path):
    """Run the commands that have not finished yet, and record each of them."""
    for name, command in commands.items():
        if is_finished(state["batches"].get(name)):
            continue
        start = time.monotonic()
        with open(path.parent / f"{name}.log", "w") as log:
            status = subprocess.run(command, stdout=log, stderr=log).returncode
        seconds = round(time.monotonic() - start)
        state["batches"][name] = {"exit": status, "seconds": seconds}
        save(path, state)
        print(f"{name}: exit {status} after {seconds} s", flush=True)


def summarize(out, names, state):
    """Yield the lines of the summary of the finished batches."""
    entries = state["batches"]
    finished = [name for name in names if is_finished(entries.get(name))]
    yield f"revision {state['revision']}"
    for program, digest in state["programs"].items():
        yield f"{program} sha256 {digest}"
    yield f"{len(finished)} of {len(names)} batches finished"
    yield from (f"missing: {name}" for name in names if name not in finished)
    counts = collections.defaultdict(collections.Counter)
    for name in finished:
        kind = name.split("-")[0]
        if kind == "kernels":
            records = json.loads((out / f"{name}.json").read_text())
            cases = json.loads((fuzz.REGRESSIONS / "cases.json").read_text())
            counts[kind].update(fuzz.summarize(records, cases))
            counts["compiled"].update(
                "no" if record["classes"][0][-1] == "invalid input" else "yes"
                for record in records
            )
        elif kind == "relations":
            for record in json.loads((out / f"{name}.json").read_text()):
                kept = "holds" if record["holds"] else "BROKEN"
                counts[kind][record["relation"], kept] += 1
        elif kind == "mutants":
            for record in json.loads((out / f"{name}.json").read_text()):
                counts[name][record["rule"], record["label"], record["class"]] += 1
        elif kind == "corpus":
            for line in (out / f"{name}.jsonl").read_text().splitlines():
                counts[name][json.loads(line)["outcome"]] += 1
        else:
            yield f"\n{name}: exit {entries[name]['exit']}"
            yield (out / f"{name}.log").read_text().strip()
    for kind, found in counts.items():
        yield f"\n{kind}: {sum(found.values())}"
        for key, count in sorted(found.items()):
            yield f"{count:6} {key if isinstance(key, str) else ' | '.join(key)}"


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("out", type=Path)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--corpus", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=min(16, os.cpu_count() or 1))
    parser.add_argument("--only", action="append", metavar="PATTERN")
    args = parser.parse_args()
    out, build = args.out.resolve(), args.build.resolve()
    if git("status", "--porcelain", "--untracked-files=no"):
        parser.error("the work tree has changes, so no revision describes the results")
    out.mkdir(parents=True, exist_ok=True)
    path = out / "campaign.json"
    now = identity(build)
    state = json.loads(path.read_text()) if path.exists() else {**now, "batches": {}}
    if any(state[key] != value for key, value in now.items()):
        parser.error(f"{out} holds the results of another revision or other programs")
    commands = batches(out, build, args.corpus.resolve(), args.jobs)
    selected = {
        name: command
        for name, command in commands.items()
        if any(fnmatch.fnmatch(name, pattern) for pattern in args.only or ["*"])
    }
    run(selected, state, path)
    (out / "summary.txt").write_text(
        "\n".join(summarize(out, list(commands), state)) + "\n"
    )
    return 0 if all(is_finished(state["batches"].get(name)) for name in selected) else 1


if __name__ == "__main__":
    sys.exit(main())
