"""Check B7. (a) Exhaustive check of the frame-audit lemmas on a small register map. (b)
Reachability audit of the current rule file: requirements that no legal call sequence
can satisfy, and modes nobody requires. Part (b) needs PyYAML, which the repository
virtual environment provides."""

import argparse
import itertools
import json
from pathlib import Path


def frame_audit(registers=3):
    """Fields read register sets; an operation writes a register set. Each
    classification must imply its claim."""
    register_sets = [
        frozenset(c)
        for n in range(registers + 1)
        for c in itertools.combinations(range(registers), n)
    ]
    checked, wrong, gaps = (
        0,
        {
            "clean audit proves frame": 0,
            "havoc by support is sound": 0,
            "observed change outside Mod refutes frame": 0,
        },
        {"clean observed audit, wrong frame": 0},
    )
    for support, actual, declared in itertools.product(
        register_sets, register_sets, (False, True)
    ):
        changes = bool(support & actual)
        frame_correct = declared or not changes
        for extra, missed in itertools.product(register_sets, repeat=2):
            over, observed = actual | extra, actual - missed
            checked += 1
            wrong["clean audit proves frame"] += (
                declared or not (support & over)
            ) and not frame_correct
            wrong["havoc by support is sound"] += changes and not (support & over)
            wrong["observed change outside Mod refutes frame"] += (
                bool(support & observed) and not declared and frame_correct
            )
            gaps["clean observed audit, wrong frame"] += (
                declared or not (support & observed)
            ) and not frame_correct
    return {"cases": checked, "lemma_failures": wrong, "expected_gaps": gaps}


def as_list(value):
    return value if isinstance(value, list) else [value]


def satisfies(state, requirement):
    mode, dirty = state
    return any(
        token in ("any", mode)
        or (token == "started" and mode != "uninit")
        or (token == "clean" and mode != "uninit" and not dirty)
        for token in as_list(requirement)
    )


def audit_rules(path, architecture):
    import yaml

    instructions = yaml.safe_load(path.read_text())["instructions"]
    units = {}
    for name, entry in instructions.items():
        if architecture not in entry.get("arch", ["wh", "bh", "quasar"]):
            continue
        for unit, rule in (entry.get("exu") or {}).items():
            units.setdefault(unit, []).append(
                (
                    name,
                    rule.get("require", "any"),
                    rule.get("set"),
                    bool(rule.get("dirty")),
                )
            )
    report = {}
    for unit, rules in sorted(units.items()):
        start = ("idle", False) if unit.startswith("noc") else ("uninit", False)
        reached, frontier = {start}, [start]
        while frontier:
            state = frontier.pop()
            for _, requirement, target, dirty in rules:
                following = (target, dirty)
                if (
                    target
                    and satisfies(state, requirement)
                    and following not in reached
                ):
                    reached.add(following)
                    frontier.append(following)
        required = {
            token for _, requirement, _, _ in rules for token in as_list(requirement)
        }
        report[unit] = {
            "rules": len(rules),
            "reachable_states": len(reached),
            "requirement_never_satisfiable": sorted(
                n for n, r, _, _ in rules if not any(satisfies(s, r) for s in reached)
            ),
            "modes_required_but_never_set": sorted(
                required
                - {"any", "started", "clean", "uninit"}
                - {t for _, _, t, _ in rules}
            ),
            "modes_set_but_never_required_by_name": sorted(
                {t for _, _, t, _ in rules if t} - required - {"idle", "uninit"}
            ),
            "dirty_modes_without_exit": sorted(
                {t for _, _, t, d in rules if d and t}
                - {token for _, r, t, d in rules if t and not d for token in as_list(r)}
            ),
        }
    return report


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--rules", type=Path)
    parser.add_argument("--out", required=True)
    args = parser.parse_args()
    output = {"frame_audit": frame_audit()}
    if args.rules:
        output["rule_file"] = {
            arch: audit_rules(args.rules, arch) for arch in ("wh", "bh")
        }
    Path(args.out).write_text(json.dumps(output, indent=1) + "\n")
    print(json.dumps(output, indent=1))


if __name__ == "__main__":
    main()
