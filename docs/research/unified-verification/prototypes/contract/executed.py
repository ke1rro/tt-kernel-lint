"""List the kernel variants that executed in the traced corpus runs.

usage: executed.py OUT.json

A program can compile variants that no core runs. A variant counts as executed only when
the instruction words in the trace match its ELF file and no other variant matches as
well as it does.
"""

import collections
import concurrent.futures
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "simtrace"))
from attribute import kernel_elfs, read_trace, split_runs  # noqa: E402

CORPUS = Path("/home/user/ttkl-env/corpus")
ROLES = ("unpack", "math", "pack")


def identity(elf):
    return elf.path.parts[-4], elf.path.parts[-3]


def variants(path):
    """Return the executed (kernel, variant, role) and the number of ambiguous runs.

    A run without records, such as that of a blank kernel, is not ambiguous.
    """
    trace, cache = path.with_suffix(".trace"), path.with_suffix(".cache")
    executed, ambiguous = set(), 0
    if not trace.exists():
        return executed, ambiguous
    for thread, entry, records in split_runs(read_trace(trace)):
        words = {(r["pc"], r["word"]) for r in records if r["pc"]}
        if not words:
            continue
        scores = collections.defaultdict(int)
        for elf in kernel_elfs(cache, thread):
            score = sum(elf.word(pc - entry + elf.entry) == word for pc, word in words)
            scores[identity(elf)] = max(scores[identity(elf)], score)
        best = max(scores.values(), default=0)
        winners = [key for key, score in scores.items() if score == best and best]
        if len(winners) == 1:
            executed.add((*winners[0], ROLES[thread]))
        else:
            ambiguous += 1
    return executed, ambiguous


def main():
    result = {}
    for target in ("wh", "bh"):
        paths = sorted((CORPUS / target).glob("ttnn-*.json"))
        with concurrent.futures.ProcessPoolExecutor(32) as pool:
            outcomes = list(pool.map(variants, paths))
        programs = {
            path.stem: sorted(found) for path, (found, _) in zip(paths, outcomes)
        }
        executed = {context for found in programs.values() for context in found}
        ambiguous = sum(count for _, count in outcomes)
        result[target] = {"programs": programs, "ambiguous_runs": ambiguous}
        print(target, len(executed), "executed contexts,", ambiguous, "ambiguous runs")
    Path(sys.argv[1]).write_text(json.dumps(result, indent=1) + "\n")


if __name__ == "__main__":
    main()
