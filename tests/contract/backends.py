"""Run a checker on one compilation context and normalize its answer.

A backend is an executable with a known command line and output:

  contract     tt-contract-check --input-log LOG --role ROLE --format=json
  prototype    uvc of docs/research/unified-verification/prototypes/contract
  init-check   tt-init-check --input-log LOG --role ROLE

The outcome of a thread is "violated", "undecided", "incomplete", "conditional",
"satisfied" or "failed". It is "failed" if the checker gave no answer for the context,
whatever the reason. It is "undecided" if no check is violated and at least one could
not be decided, "incomplete" if all checks hold but the checker reports code that it
cannot follow, and "conditional" if an assertion of the library depends on data that the
thread receives. The undecided checks of an answer include the conditional ones.
"""

import json
import os
import re
import subprocess
import sys
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PROTOTYPE = ROOT / "docs/research/unified-verification/prototypes/contract"
ARCHITECTURES = {"wh": "wormhole", "bh": "blackhole"}
ROLES = ("unpack", "math", "pack")
FINDING = re.compile(
    r"^(?P<file>/[^:\n]+):(?P<line>\d+):\d+: (?P<text>(?:definite|possible) .*)$",
    re.MULTILINE,
)
INCOMPLETE = re.compile(r"^.*: (incomplete analysis: .*)$", re.MULTILINE)


@dataclass(frozen=True)
class Answer:
    """What a backend said about one thread, and what the run cost."""

    outcome: str
    findings: tuple = ()
    undecided: tuple = ()
    error: str = ""
    result: dict = field(default_factory=dict)
    cost: dict = field(default_factory=dict)


def summarize_error(text, code):
    """Keep the lines that name an error, without directories."""
    lines = [
        line for line in text.splitlines() if "error:" in line or "-check: " in line
    ]
    chosen = "\n".join(lines) or text.strip()[-1500:] or f"exit status {code}"
    return re.sub(r"/[^\s:'\"]*/", "", chosen)[:1500]


def describe(site):
    """Name a site without source lines, which differ between ways to add contracts."""
    parts = [site["kind"], site.get("operation"), site["verdict"]]
    if "clause" in site:
        parts.append(f"{site['clause']}:{site['slot']}")
        parts.append(f"expected={site['expected']} actual={site['actual']}")
    return " ".join(part for part in parts if part)


OUTCOME_OF_VERDICT = {
    "violation": "violated",
    "possible-violation": "violated",
    "undecided": "undecided",
    "incomplete": "incomplete",
    "conditional": "conditional",
    "satisfied": "satisfied",
}


def parse_contract(text, code, kernel):
    """Interpret one JSON object per context, as uvc and tt-contract-check print it."""
    results = [json.loads(line) for line in text.splitlines() if line.startswith("{")]
    if kernel:
        results = [r for r in results if f"{r['kernel']}/{r['variant']}" == kernel]
    if len(results) != 1:
        return Answer("failed", error=summarize_error(text, code))
    sites = results[0]["sites"]
    violated = [s for s in sites if s["verdict"].startswith("violated")]
    undecided = [s for s in sites if s["verdict"] in ("undecided", "depends-on-input")]
    outcome = "violated" if violated else "undecided" if undecided else "satisfied"
    if "verdict" in results[0]:
        outcome = OUTCOME_OF_VERDICT[results[0]["verdict"]]
    return Answer(
        outcome,
        findings=tuple(sorted(map(describe, violated))),
        undecided=tuple(sorted(map(describe, undecided))),
        result=results[0],
    )


def parse_init_check(text, code, kernel):
    """Interpret the text output of tt-init-check. A finding also sets exit status 1."""
    findings = tuple(
        f"{Path(match['file']).name}:{match['line']}: {match['text']}"
        for match in FINDING.finditer(text)
    )
    incomplete = tuple(INCOMPLETE.findall(text))
    if findings or incomplete:
        outcome = "violated" if findings else "undecided"
        return Answer(outcome, findings=findings, undecided=incomplete)
    if code != 0:
        return Answer("failed", error=summarize_error(text, code))
    return Answer("satisfied")


class Backend:
    """A checker executable. Safe to use from several threads after construction.

    The prototype needs copies of LLK headers with contracts. They are written to
    `work`, which must exist, from the TT-Metal tree `metal`. A check that takes longer
    than `timeout` seconds fails, except if `measure` is set.
    """

    architectures = tuple(ARCHITECTURES)

    def __init__(
        self, name, executable, metal, work, measure=None, extra=(), timeout=None
    ):
        self.name = name
        self.timeout = timeout
        self.executable = Path(executable).resolve()
        self.measure = measure
        self.extra = list(extra)
        self.parse = parse_contract
        self.arguments = {arch: [] for arch in ARCHITECTURES}
        if name == "contract":
            self.log_option, self.extra = "--input-log", ["--format=json", *self.extra]
        elif name == "init-check":
            self.log_option, self.parse = "--input-log", parse_init_check
            self.architectures = ("wh",)
        elif name == "prototype":
            self.log_option = "--jit-log"
            self.extra += [f"-I{PROTOTYPE / part}" for part in ("lowering", "include")]
            for arch, directory in ARCHITECTURES.items():
                overlay = Path(work).resolve() / f"overlay-{arch}"
                attach(metal, directory, overlay, f"sfpu_{arch}.json")
                self.arguments[arch] = [f"--overlay={overlay / 'overlay.tsv'}"]
        else:
            raise ValueError(f"unknown backend {name}")

    def check(self, arch, log, role, kernel=""):
        """Analyze one thread. `kernel` is NAME/VARIANT, needed if the log has more."""
        command = [self.executable, self.log_option, log, "--role", role]
        command += [f"--kernel={kernel}"] if kernel else []
        command += [*self.arguments[arch], *self.extra]
        if self.measure is None:
            try:
                child = subprocess.run(
                    command,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    timeout=self.timeout,
                )
            except subprocess.TimeoutExpired:
                return Answer("failed", error=f"timeout after {self.timeout} s")
            return self.parse(decode(child.stdout), child.returncode, kernel)
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory, "output")
            child = subprocess.run(
                [self.measure, output, *command], check=True, capture_output=True
            )
            cost = json.loads(child.stdout)
            answer = self.parse(decode(output.read_bytes()), cost.pop("exit"), kernel)
        return Answer(**{**vars(answer), "cost": cost})


def decode(data):
    return data.decode("utf-8", errors="replace")


def attach(metal, architecture, out, contracts):
    """Write the annotated headers of the prototype for one architecture."""
    subprocess.run(
        [
            sys.executable,
            PROTOTYPE / "attach.py",
            Path(metal).resolve(),
            architecture,
            out,
            PROTOTYPE / "contracts" / contracts,
        ],
        check=True,
        stdout=subprocess.DEVNULL,
    )


def add_arguments(parser):
    """Add the options that select a backend and the trees it works on."""
    parser.add_argument(
        "--backend", choices=("contract", "prototype", "init-check"), required=True
    )
    parser.add_argument("--executable", type=Path, required=True)
    parser.add_argument(
        "--backend-argument", action="append", default=[], help="passed on, repeatable"
    )
    parser.add_argument(
        "--metal",
        type=Path,
        default=Path(os.environ.get("TTKL_TT_METAL_ROOT") or ROOT / "tt-metal"),
        help="TT-Metal tree, default $TTKL_TT_METAL_ROOT or the submodule",
    )
    parser.add_argument("--jobs", type=int, default=min(16, os.cpu_count() or 1))


def open_backend(args, work, measure=None):
    """Create the backend that the options of add_arguments name."""
    if not os.access(args.executable, os.X_OK) or not args.executable.is_file():
        print(f"{args.executable}: not an executable file", file=sys.stderr)
        sys.exit(2)
    return Backend(
        args.backend, args.executable, args.metal, work, measure, args.backend_argument
    )
