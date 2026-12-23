"""The 33 probe kernels of docs/probe.py with a verdict per thread and the settings for
a device run.

A thread is labelled "violated" when some feasible path breaks a hardware requirement.
Two differences from the LLK
documentation follow from that: `wrong` and similar cases leave the unpack thread clean,
because the unpack programs for
addition and multiplication are the same, and `callback*` is clean, because
`reduce_uninit` does not depend on the
operation that is set up when it runs.
"""

import importlib.util
from pathlib import Path

_SPEC = importlib.util.spec_from_file_location(
    "probe", Path(__file__).resolve().parents[5] / "probe.py"
)
_PROBE = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(_PROBE)

_NOT_INITIALIZED = {"unpack": "violated", "math": "violated"}
_WRONG_MATH = {"math": "violated"}

LABELS = {
    "base": {},
    "omit": _NOT_INITIALIZED,
    "wrong": _WRONG_MATH,
    "destructor": _WRONG_MATH,
    "direct": _WRONG_MATH,
    "dialect": _NOT_INITIALIZED,
    "no_wait": {"unpack": "violated"},
    "no_release": {"pack": "violated"},
    "indirect": _WRONG_MATH,
    "same": {},
    "sametrue": {},
    "samefalse": {},
    "inverted": _WRONG_MATH,
    "invertedtrue": _WRONG_MATH,
    "invertedfalse": _WRONG_MATH,
    "rowROWmath": {},
    "rowROWunpack": {},
    "rowCOLmath": _NOT_INITIALIZED,
    "rowCOLunpack": _NOT_INITIALIZED,
    "rawROWmath": {},
    "rawROWunpack": {},
    "rawCOLmath": _NOT_INITIALIZED,
    "rawCOLunpack": _NOT_INITIALIZED,
    "loop1": {},
    "expanded1": {},
    "loop2": _WRONG_MATH,
    "expanded2": _WRONG_MATH,
    "ema_clear_previous_output": {},
    "ema_tile": _WRONG_MATH,
    "singlemath": {},
    "singleunpack": {},
    "callbackmath": {},
    "callbackunpack": {},
}

_REDUCE = {"inputs": [0x3F80, 0x3F80]}
RUNS = {
    name: _REDUCE
    for name in ("singlemath", "singleunpack", "callbackmath", "callbackunpack")
}


def cases(source):
    variants = dict(_PROBE.cases(source))
    if variants.keys() != LABELS.keys():
        raise ValueError("labels and variants differ")
    yield from variants.items()
