"""Check B2. (a) Python model of the LLK Sanitizer equals the compiled headers on every
reachable state and event of a finite alphabet. (b) Compare that model, and the
three-valued contract monitor, with a concrete ground truth."""

import argparse
import json
import subprocess
import tempfile
from collections import Counter, deque
from pathlib import Path


def san_step(state, event):
    status, op, params, snap, operand, silent = state
    seated = field = drift = 0
    if event == "silent+":
        return (0, 0, 0), (status, op, params, snap, operand, True)
    if event == "silent-":
        return (0, 0, 0), (status, op, params, snap, operand, False)
    if event in ("initB", "execB", "uninitB"):
        kind, target, args = {"i": "i", "e": "x", "u": "u"}[event[0]], "B", None
    else:
        kind, args = event.split(":")
        target = "A"
    n = len(operand)
    if kind == "c":
        operand = tuple(o if a == "-" else a for o, a in zip(operand, args))
        return (0, 0, 0), (status, op, params, snap, operand, silent)
    width = len(params)
    p_args, f_args = (args[:width], args[width:]) if args else ("-" * width, "-" * n)
    if kind == "i":
        params = tuple("?" if a == "-" else a for a in p_args)
        snap = tuple("?" if a == "-" else a for a in f_args)
        return (0, 0, 0), ("I", target, params, snap, operand, silent)
    if op != target:
        return (0 if silent else 1, 0, 0), state
    if not silent:
        field += sum(a != "-" and a != known for a, known in zip(p_args, params))
        field += sum(a != "-" and a != known for a, known in zip(f_args, operand))
        drift += any(s != "?" and s != o for s, o in zip(snap, operand))
    return (seated, field, drift), (
        "X" if kind == "x" else "U",
        op,
        params,
        snap,
        operand,
        silent,
    )


def parse(key):
    return (
        key[0],
        key[1],
        tuple(key[2:4]),
        tuple(key[4:6]),
        tuple(key[6:8]),
        key[8] == "s",
    )


def compare_with_headers(include, compiler):
    source = Path(__file__).with_name("b2_sanitizer_table.cpp")
    with tempfile.TemporaryDirectory() as work:
        binary = str(Path(work) / "table")
        subprocess.run(
            [
                compiler,
                "-std=c++20",
                "-O1",
                "-DLLK_SAN_ENABLE",
                "-DENABLE_LLK_ASSERT",
                "-DLLK_SAN_SETTING_HOST_DEPS=1",
                f"-I{include}",
                "-o",
                binary,
                str(source),
            ],
            check=True,
        )
        rows = subprocess.run(
            [binary], check=True, capture_output=True, text=True
        ).stdout.splitlines()
    states, mismatches, reports = set(), [], Counter()
    for row in rows:
        key, event, seated, field, drift, target = row.split("\t")
        states.add(key)
        expected = (int(seated), int(field), int(drift)), parse(target)
        reports["silent" if expected[0] == (0, 0, 0) else "reporting"] += 1
        if san_step(parse(key), event) != expected:
            mismatches.append(row)
    return {
        "reachable_states": len(states),
        "transitions_compared": len(rows),
        "transition_reports": dict(reports),
        "mismatches": len(mismatches),
        "first_mismatches": mismatches[:5],
    }


def contract_step(monitor, event):
    """Three-valued contract monitor: status aware, a discarded configuration write is
    unknown, Kleene conjunction."""
    status, params, snap, operand = monitor
    kind, declared_p, declared_f, p, f = event
    p_seen, f_seen = p if declared_p else "?", f if declared_f else "?"
    if kind == "c":
        return None, (status, params, snap, f_seen)
    if kind == "i":
        return None, ("I", p_seen, f_seen, operand)
    if kind == "h":
        return None, (status, params, snap, "?")

    def eq(a, b):
        return "unknown" if "?" in (a, b) else ("ok" if a == b else "violated")

    parts = [
        "ok" if status in "IX" else "violated",
        eq(params, p_seen),
        eq(operand, f_seen),
        eq(snap, operand),
    ]
    verdict = (
        "violated" if "violated" in parts else "unknown" if "unknown" in parts else "ok"
    )
    return verdict, ("X" if kind == "x" else "U",) + monitor[1:]


def truth_step(truth, event):
    status, params, snap, operand = truth
    kind, _, _, p, f = event
    if kind == "c" or kind == "h":
        return None, (status, params, snap, f)
    if kind == "i":
        return None, ("I", p, f, operand)
    ok = status in "IX" and params == p and operand == f and snap == operand
    return ("ok" if ok else "violated"), ("X" if kind == "x" else "U",) + truth[1:]


def san_view(event):
    kind, declared_p, declared_f, p, f = event
    if kind == "c":
        return "c:" + (f if declared_f else "-")
    return f"{kind}:" + (p if declared_p else "-") + (f if declared_f else "-")


def cause(event, truth, san):
    kind, declared_p, declared_f, p, f = event
    status, params, snap, operand = truth
    found = []
    if status == "U":
        found.append("status_not_checked")
    if san[4][0] not in ("?", operand):
        found.append("stale_operand")
    if (declared_p and san[2][0] == "?") or (declared_f and san[4][0] == "?"):
        found.append("unknown_record_reported")
    if san[3][0] == "?" or not declared_p or not declared_f or san[2][0] == "?":
        found.append("undeclared_value_not_compared")
    return "+".join(found) or "other"


def compare_with_truth(unhooked_write):
    values, flags = "12", (True, False)
    events = [("c", True, d, "1", f) for d in flags for f in values]
    events += [
        (k, dp, df, p, f)
        for k in "ixu"
        for dp in flags
        for df in flags
        for p in values
        for f in values
    ]
    if unhooked_write:
        events += [("h", False, False, "1", f) for f in values]
    start = [
        (
            ("U", "1", "1", operand),
            ("U", "-", ("?",), ("?",), ("?",), False),
            ("U", "?", "?", "?"),
        )
        for operand in values
    ]
    paths = {s: () for s in start}
    queue = deque(start)
    sanitizer, contract, witnesses, causes = Counter(), Counter(), {}, Counter()
    while queue:
        node = queue.popleft()
        truth, san, monitor = node
        for event in events:
            real, truth_next = truth_step(truth, event)
            if event[0] == "h":
                counts, san_next = (0, 0, 0), san
                verdict, monitor_next = None, (
                    monitor
                    if unhooked_write == "unseen"
                    else contract_step(monitor, event)[1]
                )
            else:
                counts, san_next = san_step(san, san_view(event))
                verdict, monitor_next = contract_step(monitor, event)
            if real:
                pair = real, "report" if any(counts) else "silent"
                sanitizer["/".join(pair)] += 1
                contract[f"{real}/{verdict}"] += 1
                if pair in (("ok", "report"), ("violated", "silent")):
                    why = cause(event, truth, san)
                    causes["/".join(pair) + ":" + why] += 1
                    witnesses.setdefault(
                        "sanitizer " + "/".join(pair) + ":" + why, [*paths[node], event]
                    )
                if (real, verdict) in (("ok", "violated"), ("violated", "ok")):
                    witnesses.setdefault(
                        f"contract {real}/{verdict}", [*paths[node], event]
                    )
            target = truth_next, san_next, monitor_next
            if target not in paths:
                paths[target] = (*paths[node], event)
                queue.append(target)
    return {
        "joint_states": len(paths),
        "sanitizer_truth_vs_report": dict(sorted(sanitizer.items())),
        "contract_monitor_truth_vs_verdict": dict(sorted(contract.items())),
        "off_diagonal_causes": dict(sorted(causes.items())),
        "shortest_witnesses": {
            k: [list(e) for e in v] for k, v in sorted(witnesses.items())
        },
    }


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--include",
        required=True,
        help="tt-llk tools/include directory at the pinned revision",
    )
    parser.add_argument("--compiler", default="clang++")
    parser.add_argument("--out", required=True)
    args = parser.parse_args()
    result = {
        "event_tuple": [
            "kind c=configure i=init x=execute u=uninit h=unhooked write",
            "param declared",
            "operand declared",
            "param value",
            "operand value",
        ],
        "model_vs_compiled_headers": compare_with_headers(args.include, args.compiler),
        "all_writes_hooked": compare_with_truth(None),
        "unhooked_write_unseen_by_monitor": compare_with_truth("unseen"),
        "unhooked_write_as_havoc_in_monitor": compare_with_truth("havoc"),
    }
    Path(args.out).write_text(json.dumps(result, indent=1) + "\n")
    print(
        json.dumps({k: v for k, v in result.items() if k != "event_tuple"}, indent=1)[
            :6500
        ]
    )
