"""Check the static verdicts against what the monitor saw in running programs.

usage: monitor_join.py OUT.json MONITOR.json EXECUTED.json STATIC_WH.jsonl
       STATIC_BH.jsonl

MONITOR.json comes from monitor_corpus.py and EXECUTED.json from executed.py. Only
variants that ran in a program that finished under the monitor are compared, by program,
kernel, thread, clause and slot:
  missed       the monitor reports a slot for which the static backend neither claims a
               violation nor leaves the use undecided. This refutes the static backend
  undecided    the monitor reports a slot that the static backend leaves undecided
  unconfirmed  the static backend claims a violation on all states of a variant that ran
               and the monitor reports nothing. This refutes the claim
"""

import collections
import json
import sys
from pathlib import Path

UNITS = {"Unpack", "Fpu", "Sfpu", "Pack"}


def slot_name(report):
    if report["clause"] in ("window", "balance"):
        return f"{report['unit']}[{report['slot']}]"
    return report["clause"] if report["unit"] in UNITS else str(report["slot"])


def static_verdicts(path):
    """Map (kernel, variant, role) to the verdicts of each (clause, slot)."""
    result = {}
    for line in open(path):
        row = json.loads(line)
        slots = collections.defaultdict(set)
        for site in row["result"]["sites"]:
            for pair in site.get("failed", ()):
                slots[tuple(pair.split(":", 1))].add(site["verdict"])
            for pair in site.get("unknown", ()):
                slots[tuple(pair.split(":", 1))].add("undecided")
        result[row["kernel"], row["variant"], row["role"]] = slots
    return result


def compare(monitor, programs, static):
    seen, claimed = collections.defaultdict(set), collections.defaultdict(set)
    rows = collections.Counter()
    for program in monitor["finished_programs"]:
        contexts = [tuple(context) for context in programs[program]]
        for report in monitor["reports"].get(program, ()):
            place = report["kernel"], report["role"], report["clause"]
            slot = place[2], slot_name(report)
            verdicts = set()
            for context in contexts:
                if (context[0], context[2]) == place[:2]:
                    verdicts |= static[context].get(slot, set())
            seen[(*place[:2], *slot)] |= verdicts or {"missed"}
        reported = {
            (r["kernel"], r["role"], r["clause"], slot_name(r))
            for r in monitor["reports"].get(program, ())
        }
        for kernel, variant, role in contexts:
            rows["contexts"] += 1
            for slot, verdicts in static[kernel, variant, role].items():
                if "violated-on-all-states" in verdicts:
                    key = (kernel, role, *slot)
                    claimed[key].add(key in reported)
    return {
        "contexts_compared": rows["contexts"],
        "reported_slots": {" ".join(k): sorted(v) for k, v in sorted(seen.items())},
        "missed": [" ".join(k) for k, v in sorted(seen.items()) if "missed" in v],
        "undecided": [
            " ".join(k) for k, v in sorted(seen.items()) if v == {"undecided"}
        ],
        "claims_on_all_states": len(claimed),
        "unconfirmed": [" ".join(k) for k, v in sorted(claimed.items()) if not all(v)],
    }


def main():
    out, monitor, executed = (Path(arg) for arg in sys.argv[1:4])
    monitor, executed = json.loads(monitor.read_text()), json.loads(
        executed.read_text()
    )
    result = {}
    for target, path in zip(("wh", "bh"), sys.argv[4:]):
        found = compare(
            monitor[target], executed[target]["programs"], static_verdicts(path)
        )
        result[target] = found
        print(target, {k: v for k, v in found.items() if k != "reported_slots"})
        print(f"   {len(found['reported_slots'])} reported slots")
    out.write_text(json.dumps(result, indent=1) + "\n")


if __name__ == "__main__":
    main()
