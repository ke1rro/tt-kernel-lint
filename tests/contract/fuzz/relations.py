#!/usr/bin/env python3
"""Change generated kernels without changing their meaning and compare the answers.

usage: relations.py --executable PATH [--seeds FIRST-LAST] [--budget SECONDS]
                    [--configuration ARCH-MACROS]... [--out OUT.json] [--jobs N]
                    [--metal DIR] [--sfpi DIR]

Every seed gives a valid and a broken kernel (generate.py), and each relation of
RELATIONS changes both. The device does the same work before and after the change. The
strength of a relation says what the tool must do:

  equal   every property has the same verdict, and the findings are the same
  weaker  a property may become less certain, but must not change between "satisfied"
          and a violation

The exit status is 1 if a relation does not hold, 2 for a usage error, 3 if the budget
ended first and all relations hold so far, and 0 otherwise.
"""

import argparse
import collections
import concurrent.futures
import json
import random
import re
import sys
import tempfile
import time

import fuzz
import generate

OPAQUE = "const uint32_t opaque = get_arg_val<uint32_t>(7);"
ENTRY = "void kernel_main() {"
FORMATS = ("format", "format_a", "format_b", "pack_format")
IDEMPOTENT = ("init", "sfpu_init", "pack_init", *FORMATS)
UNCERTAIN = ("conditional", "undecided", "incomplete")
INDEPENDENT = (
    {"wait_front"},
    {"pop_front"},
    {"wait_front", "reserve_back"},
    {"format", "pack_format"},
    {"format_a", "pack_format"},
    {"format_b", "pack_format"},
    {"wait_front", "pack_format"},
)


def rename(_, statements):
    text, _ = generate.render(statements)
    names = {"n0": "tiles", "n1": "blocks", "i0": "outer", "i2": "inner"}
    return re.sub(
        r"(?m)^#.*|\b(?:n0|n1|i0|i2)\b",
        lambda match: names.get(match[0], match[0]),
        text,
    )


def add_arithmetic(rng, statements):
    """Insert statements without an effect before some calls."""
    lines, calls = split(statements)
    lines[lines.index(ENTRY)] += f"\n{OPAQUE}"
    for number, line in enumerate(sorted(rng.sample(calls, len(calls) // 4 + 1))):
        unused = f"[[maybe_unused]] const uint32_t unused{number}"
        lines[line] = f"{unused} = opaque * 3 + {number};\n;{lines[line]}"
    return "\n".join(lines)


def split(statements):
    """Return the lines of a kernel and the indices of the lines with calls."""
    text, positions = generate.render(statements)
    start = text.split("\n").index(ENTRY)
    calls = sorted(line - 1 for line in positions.values() if line - 1 > start)
    return text.split("\n"), calls


def choose_block(rng, calls):
    """Return the first and the last of some neighbouring lines with calls."""
    first = rng.choice(calls)
    last = first
    while last + 1 in calls and rng.random() < 0.8:
        last += 1
    return first, last


def use_function(rng, statements):
    """Move neighbouring calls into a function that is always inlined."""
    lines, calls = split(statements)
    first, last = choose_block(rng, calls)
    body = lines[first : last + 1]
    lines[first : last + 1] = ["moved();"]
    lines.insert(lines.index(ENTRY), "\n".join(["ALWI void moved() {", *body, "}"]))
    return "\n".join(lines)


def split_by_branch(rng, statements):
    """Copy neighbouring calls into both sides of a branch."""
    lines, calls = split(statements)
    first, last = choose_block(rng, calls)
    body = lines[first : last + 1]
    branch = ["if (opaque != 0) {", *body, "} else {", *body, "}"]
    lines[first : last + 1] = branch
    lines[lines.index(ENTRY)] += f"\n{OPAQUE}"
    return "\n".join(lines)


def unroll(rng, statements):
    """Take the first iteration out of a loop."""
    loops = [(p, s) for p, s in generate.walk(statements) if s[0] == "loop"]
    path, (_, count, body) = rng.choice(loops)
    if isinstance(count, str):
        new = [("if", count, [*body, ("loop", f"{count} - 1", body)], [])]
    else:
        new = [*body, ("loop", count - 1, body)]
    return generate.render(generate.replace(statements, path, new))[0]


def reorder(rng, statements):
    """Exchange two neighbouring calls that do not affect each other."""
    calls = dict(generate.walk(statements))
    pairs = []
    for path, first in calls.items():
        following = (*path[:-1], path[-1] + 1)
        second = calls.get(following)
        if second and first != second and {first[0], second[0]} in INDEPENDENT:
            pairs.append((path, following))
    if not pairs:
        return None
    path, following = rng.choice(pairs)
    changed = generate.replace(statements, path, [calls[following]])
    return generate.render(generate.replace(changed, following, [calls[path]]))[0]


def repeat_init(rng, statements):
    """Repeat a call that only configures the hardware."""
    calls = [(p, s) for p, s in generate.walk(statements) if s[0] in IDEMPOTENT]
    if not calls:
        return None
    path, call = rng.choice(calls)
    return generate.render(generate.replace(statements, path, [call, call]))[0]


RELATIONS = {
    "rename variables": (rename, "equal"),
    "add arithmetic": (add_arithmetic, "equal"),
    "use an inlined function": (use_function, "equal"),
    "same code in both branches": (split_by_branch, "weaker"),
    "unroll a loop once": (unroll, "weaker"),
    "reorder independent calls": (reorder, "equal"),
    "repeat an init": (repeat_init, "equal"),
}


def holds(strength, before, after):
    """Whether the answers for one thread satisfy a relation."""
    if "failed" in (before.outcome, after.outcome):
        return before.outcome == after.outcome
    old, new = before.result["properties"], after.result["properties"]
    if strength == "equal":
        return old == new and set(before.findings) == set(after.findings)
    return all(
        ("violation" in old[name]) == ("violation" in new[name])
        or old[name] in UNCERTAIN
        or new[name] in UNCERTAIN
        for name in old
    )


def variants(seed, configuration):
    """Yield (kind, relation, text) of a seed. The relation of the original is ""."""
    for kind, statements in fuzz.kernels(seed, configuration):
        yield kind, "", generate.render(statements)[0]
        for name, (change, _) in RELATIONS.items():
            rng = random.Random(f"{name} {seed} {configuration} {kind}")
            changed = change(rng, statements)
            if changed is not None:
                yield kind, name, changed


def compare(jobs, answers):
    """Yield a record for each relation and role that was checked."""
    originals = {job[:3]: a for job, a in zip(jobs, answers) if not job[3]}
    for (seed, configuration, kind, name, text), after in zip(jobs, answers):
        before = originals[seed, configuration, kind]
        if not name or before is None or after is None:
            continue
        for role, answer in after.items():
            yield {
                "relation": name,
                "seed": seed,
                "configuration": configuration,
                "kind": kind,
                "role": role,
                "holds": holds(RELATIONS[name][1], before[role], answer),
                "before": summary(before[role]),
                "after": summary(answer),
                "text": text,
            }


def summary(answer):
    if answer.outcome == "failed":
        return [answer.error.split("\n")[0]]
    return [answer.result["properties"], sorted(set(answer.findings))]


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    fuzz.add_arguments(parser)
    args = fuzz.parse_arguments(parser)
    first, last = map(int, args.seeds.split("-"))
    deadline = time.monotonic() + args.budget
    jobs = [
        (seed, configuration, *variant)
        for seed in range(first, last + 1)
        for configuration in args.configuration or fuzz.CONFIGURATIONS
        for variant in variants(seed, configuration)
    ]
    with tempfile.TemporaryDirectory() as work:
        checker = fuzz.Checker(args.executable, args.metal, args.sfpi, work)

        def answer(job):
            in_time = time.monotonic() < deadline
            return checker.answer(job[4], job[1]) if in_time else None

        with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
            answers = list(pool.map(answer, jobs))
    records = list(compare(jobs, answers))
    left_out = answers.count(None)
    counts = collections.Counter((r["relation"], r["holds"]) for r in records)
    print(f"{len(jobs)} kernels, {left_out} left out")
    for (name, kept), count in sorted(counts.items()):
        print(f"{count:6} {name} | {'holds' if kept else 'BROKEN'}")
    if args.out:
        args.out.write_text(json.dumps(records, indent=1) + "\n")
    broken = any(not record["holds"] for record in records)
    return 1 if broken else 3 if left_out else 0


if __name__ == "__main__":
    sys.exit(main())
