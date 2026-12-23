"""Decode the monitor region that runner.cpp reads back from L1. The layout follows
include/ttc/monitor.hpp."""

EVENTS = (
    "",
    "configure",
    "reconfigure",
    "init",
    "execute",
    "uninit",
    "unsupported",
    "exit",
    "window",
    "registers",
)
CLAUSES = (
    "",
    "seat",
    "live",
    "field",
    "snapshot",
    "teardown",
    "window",
    "balance",
    "assertion",
    "owner",
)
UNITS = (
    "Unpack",
    "Fpu",
    "Sfpu",
    "Pack",
    "DestSection",
    "ReadableTiles",
    "WritableTiles",
    "SharedRegister",
)
THREADS = ("unpack", "math", "pack")
CAPACITY = 6
LOG_WORDS = 3 + 4 * CAPACITY


def logs(region, start):
    """Return the log of each thread. `start` is the word offset of Region::logs."""
    result = {}
    for position, thread in enumerate(THREADS):
        words = region[start + position * LOG_WORDS :][:LOG_WORDS]
        events, count, undecided = words[:3]
        reports = []
        for entry in range(min(count, CAPACITY)):
            site, tag, expected, actual = words[3 + 4 * entry :][:4]
            reports.append(
                {
                    "site": site,
                    "event": EVENTS[tag >> 24],
                    "clause": CLAUSES[tag >> 16 & 0xFF],
                    "unit": UNITS[tag >> 8 & 0xFF],
                    "slot": tag & 0xFF,
                    "expected": expected,
                    "actual": actual,
                }
            )
        result[thread] = {
            "events": events,
            "count": count,
            "undecided": undecided,
            "reports": reports,
        }
    return result
