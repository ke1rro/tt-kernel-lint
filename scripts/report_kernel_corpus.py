"""Generate the coverage and findings tables from measured ttkl context runs."""

import csv
import re
import shlex
from collections import Counter, defaultdict
from pathlib import Path
from statistics import median

from run_kernel_corpus import OUT, output, read

REPORT = OUT / "reports"


def table(name, rows, columns):
    with (REPORT / (name + ".csv")).open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=columns.split())
        writer.writeheader()
        writer.writerows(rows)


def outcome(path):
    log = path / "jit.log"
    if log.exists():
        summaries = re.findall(
            r"^=+ (.*?) in [0-9.]+s.*?=+$", log.read_text(errors="replace"), re.M
        )
        if summaries:
            return summaries[-1]
        results = re.findall(
            r"^\[\s*(PASSED|FAILED|SKIPPED)\s*\] (\d+) tests?\.",
            log.read_text(errors="replace"),
            re.M,
        )
        if results:
            return ", ".join(n + " " + result.lower() for result, n in results)
    return "unknown"


def review_key(row):
    fields = ("source", "variant", "role", "site", "check", "message")
    return "|".join(row[field] for field in fields)


def update_reviews(findings, columns):
    path = OUT / "review.csv"
    existing = {}
    if path.exists():
        with path.open(newline="", encoding="utf-8-sig") as stream:
            for row in csv.DictReader(stream):
                existing[review_key(row)] = row
    with path.open("a", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=columns.split())
        if not stream.tell():
            writer.writeheader()
        for row in findings:
            key = review_key(row)
            if key not in existing:
                writer.writerow(row)
                existing[key] = row
            else:
                for field in ("classification", "evidence"):
                    row[field] = existing[key][field]


def main():
    REPORT.mkdir(exist_ok=True)
    env = read(OUT / "environment.json")
    inventory = read(OUT / "inventory.json")
    progress = read(OUT / "progress.json", {})
    captures = read(OUT / "captures.json", {})
    review = read(OUT / "reviews.json", {})
    measured = []
    sizes = 0
    findings = []
    failures = []
    runs = []
    for path, case in read(OUT / "test_cases.json", {}).items():
        if case["code"]:
            failures.append(dict(stage="collection", node=path, detail=case["log"]))
    roles = defaultdict(set)
    incomplete = set()
    variants = defaultdict(set)
    for node, item in progress.items():
        if not item["capture"] or Path(item["capture"]).name not in captures:
            failures.append(
                dict(
                    stage="capture or pending replay",
                    capture=item["capture"],
                    detail=item["log"],
                    node=node,
                )
            )
    for key, directory in captures.items():
        path = Path(directory)
        manifest = read(path / "manifest.json")
        sizes += int(output("du", "-sk", path).split()[0])
        hardware = outcome(path)
        node = manifest["command"][-1]
        if path.name.startswith("cli."):
            node = shlex.join(manifest["command"])
        if hardware == "unknown" and path.name.startswith("cli."):
            hardware = "host exit " + str(manifest["child_exit_code"])
        runs.append(
            dict(
                capture=key,
                node=node,
                outcome=hardware,
                child_exit=manifest["child_exit_code"],
                verified=manifest["ok"],
                contexts=len(manifest["contexts"]),
            )
        )
        if not manifest["ok"] or manifest["child_exit_code"]:
            failures.append(
                dict(
                    stage="child" if manifest["child_exit_code"] else "verification",
                    capture=key,
                    detail=str(path / "manifest.json"),
                    node=node,
                )
            )
        for i, ctx in enumerate(manifest["contexts"]):
            source = ctx["kernel_source"].removeprefix(env["metal"] + "/")
            result = OUT / "results" / key / f"{i}.json"
            data = read(result, {})
            identity = dict(
                capture=key,
                source=source,
                kernel=ctx["kernel"],
                variant=ctx["variant"],
                role=ctx["role"],
            )
            group = (key, source, ctx["variant"])
            variants[source].add(group)
            if data.get("ok"):
                roles[group].add(ctx["role"])
            else:
                incomplete.add(group)
                failures.append(
                    dict(
                        stage="analysis" if data else "pending replay",
                        capture=key,
                        detail=str(result.with_suffix(".err")),
                        node=node,
                    )
                )
            measured.append(
                dict(
                    **identity,
                    outcome=hardware,
                    verified=ctx["ok"],
                    analyzed=data.get("ok", False),
                    seconds=data.get("seconds", 0),
                    rss_kib=data.get("rss_kib", 0),
                    result=str(result),
                )
            )
            for diag in data.get("diagnostics", []):
                loc = diag["location"]
                filename = loc["file"].removeprefix(env["metal"] + "/")
                site = f"{filename}:{loc['line']}:{loc['column']}"
                fields = dict(
                    **identity, site=site, check=diag["check"], message=diag["message"]
                )
                classification, evidence = review.get(
                    review_key(fields), ["unresolved", ""]
                )
                findings.append(
                    dict(
                        **fields,
                        confidence=diag["confidence"],
                        classification=classification,
                        evidence=evidence,
                        result=str(result),
                    )
                )
    coverage = []
    for source in sorted(inventory.keys() | variants.keys()):
        groups = variants[source]
        status = "uncovered"
        reason = "No captured compute context"
        if "/quasar/" in source or "/blackhole/" in source:
            status = "unsupported"
            reason = "Other architecture in source path"
        elif not inventory.get(source, {}).get("entry", True):
            reason = "No direct entry point detected. Inspect helper or macro."
        if groups:
            complete = all(
                g not in incomplete and roles[g] == {"unpack", "math", "pack"}
                for g in groups
            )
            status = "analyzed" if complete else "partial"
            if not any(roles[g] for g in groups):
                status = "captured"
            reason = "" if complete else "Incomplete roles or failed analysis"
        coverage.append(
            dict(
                source=source,
                status=status,
                reason=reason,
                variants=len({g[-1] for g in groups}),
                factories=";".join(inventory.get(source, {}).get("factories", [])),
            )
        )
    table("captures", runs, "capture node outcome child_exit verified contexts")
    table("coverage", coverage, "source status reason variants factories")
    table(
        "performance",
        measured,
        "capture source kernel variant role outcome verified "
        "analyzed seconds rss_kib result",
    )
    cols = (
        "capture source kernel variant role site check confidence "
        "message classification evidence result"
    )
    update_reviews(findings, cols)
    table("diagnostics", findings, cols)
    table(
        "missing_rules",
        [d for d in findings if d["classification"] == "missing API rule"],
        cols,
    )
    table("failures", failures, "stage capture detail node")
    times = [x["seconds"] for x in measured if x["seconds"]]
    unique_findings = {
        (d["source"], d["variant"], d["role"], d["site"], d["check"], d["message"])
        for d in findings
    }
    distinct = {(x["source"], x["variant"], x["role"]) for x in measured}
    duration = sum(x["seconds"] for x in progress.values())
    success = sum(x["analyzed"] for x in measured)
    lines = [
        "# Wormhole corpus",
        "",
        f"TT-Metal `{env['revision']}`, ttkl `{env['ttkl']}`",
        f"\n{len(captures)} captures, {len(measured)} contexts, "
        f"{success} successful analyses.",
        f"\n{len(distinct)} distinct source, variant and role combinations.",
        f"\n{len(findings)} diagnostic occurrences, {len(unique_findings)} distinct.",
        f"\nCapture directories occupy {sizes / 2**20:.2f} GiB.",
        f"\nCapture wall time for scheduled cases {duration:.1f} s.",
    ]
    if times:
        lines.append(
            f"\nAnalysis total {sum(times):.2f} s, "
            f"mean {sum(times)/len(times):.3f} s, median {median(times):.3f} s, "
            f"peak RSS {max(x['rss_kib'] for x in measured)} KiB."
        )
    for title, values in [
        ("Hardware or host outcomes", [r["outcome"] for r in runs]),
        ("Verification and execution issues", [r["stage"] for r in failures]),
        ("Coverage", [x["status"] for x in coverage]),
        ("Diagnostics", [d["check"] + " " + d["confidence"] for d in findings]),
        ("Review", [d["classification"] for d in findings]),
    ]:
        lines.extend(["", "## " + title, ""])
        lines.extend(
            f"- {name} — {count}" for name, count in Counter(values).most_common()
        )
    lines.extend(["", "## Slowest contexts", ""])
    for x in sorted(measured, key=lambda x: -x["seconds"])[:10]:
        lines.append(f"- {x['kernel']}/{x['variant']} {x['role']} — {x['seconds']} s")
    (REPORT / "summary.md").write_text("\n".join(lines) + "\n")


if __name__ == "__main__":
    main()
