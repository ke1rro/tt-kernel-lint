"""Check the static solver on the counterexamples of results/B-checks/b8_kernels.cpp.

usage: solver_regressions.py RESULT.json
RESULT.json is the output of b8_prototype.py, which runs the solver and the monitor on
the same source. A site may be
satisfied on every state only when the monitor never reports the kernel, and may claim a
violation only when it does.
"""

import json
import sys

SECONDS = 0.1
KERNELS = {"stale_counter", "growing_window", "recursive_drop"}
USE = 10


def main():
    data = json.load(open(sys.argv[1]))
    problems = []
    for name in sorted(KERNELS):
        sites = data["static"][name]["sites"]
        if [site["kind"] for site in sites] != [USE]:
            problems.append(
                f"{name}: expected one window use, "
                f"found {[site['kind'] for site in sites]}"
            )
            continue
        site, reports = sites[0], [
            run["reports"] for run in data["monitor"][name].values()
        ]
        is_cleared = site["satisfied"] > 0 and site["undecided"] + site["violated"] == 0
        is_claimed = site["violated"] > 0 or site["last_iteration"]
        if is_cleared and any(reports):
            problems.append(
                f"{name}: cleared, but the monitor reports {max(reports)} violations"
            )
        if is_claimed and not any(reports):
            problems.append(f"{name}: claimed, but the monitor reports nothing")
    for name, entry in data["static"].items():
        if entry["seconds"] > SECONDS:
            problems.append(f"{name}: {entry['seconds']:.3f} s")
    print(
        "\n".join(problems)
        or f"{len(data['static'])} kernels consistent with the monitor"
    )
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
