#!/usr/bin/env python3
"""Change one statement in real kernels and compare the answers of tt-contract-check.

usage: mutate.py MANIFEST OUT.json --executable PATH [--split development|holdout]
                 [--seed N] [--limit N] [--jobs N] [--metal DIR] [--sfpi DIR]

MANIFEST is written by tests/corpus/unpack.py. For each rule and architecture, up to
--limit mutants are drawn from the TTNN kernels of the split, evenly over the sources.

SFPI GCC compiles the original and the mutant, and both are interpreted with each of the
RUNTIME_ARGUMENTS. The evidence for a thread is

  same code      the compiler produces the same program, so the mutant is equivalent
  not reached    another program, but no run comes to the changed statement
  same trace     another program that unpacks, computes and packs with the same
                 instructions and the same configuration in these runs
  configuration  the same instructions with another configuration
  instructions   the unit executes other instructions
  not guarded    a buffer is popped or pushed, but its counters are never checked

RULES says which evidence proves that a mutant is invalid, and why, and which evidence
in all threads proves that it is equivalent. "code" stands for any other program in
which a run comes to the changed statement.

The exit status is 1 if more than a tenth of the mutants does not compile, because such
mutants say nothing about the tool, and 0 otherwise. It does not judge the answers.
"""

import argparse
import collections
import concurrent.futures
import json
import multiprocessing
import os
import random
import re
import shutil
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

import device_code

import backends  # isort: skip

COMMENT = re.compile(r"/\*.*?\*/|//[^\n]*", re.DOTALL)
INCLUDE = re.compile(r'#include "([^"]+)"')
OBJECT_DIRECTORY = re.compile(r" -o (\S+)/trisc\d/")
CALL_ARGUMENTS = r"\s*(?:<[^;{}]*>)?\s*\([^;{}]*\)\s*;"
INIT = r"(?!\w*(?:init_common|uninit))\w*init\w*"
BUFFER = r"[\w:]+(?:\.get_cb_id\(\))?"
BUFFER_USE = re.compile(rf"\w*init\w*\s*(?:<[^;{{}}]*>)?\(\s*({BUFFER})\s*[,)]")
LOOP = re.compile(r"\bfor\s*\([^{}]*\)\s*\{")
TIMEOUT = 60
MAX_UNCOMPILED = 0.1
PROPERTIES = ("configuration", "windows", "shared-registers")
DEFINITION = re.compile(r"\b(?:void\s+(?=\w+\s*\()|auto\s+(?=\w+\s*=\s*\[))(\w+)")
SECTION = "reg_api.h: a section of Dst needs acquire, commit, wait and release"
PROGRAMS = "the unit executes other instructions than in the original kernel"
FORMATS = "the unit uses another configuration than in the original kernel"
TILES = "cb_api.h: tiles must be waited for or reserved before their use"


def statements(text, pattern):
    """Yield the matches of calls to a function whose name matches `pattern`."""
    plain = COMMENT.sub(lambda match: re.sub(r"[^\n]", " ", match[0]), text)
    call = rf"(?<=[;{{}}\n])\s*(?P<text>(?:\w+::)*{pattern}{CALL_ARGUMENTS})"
    yield from re.finditer(call, plain)


def substitute(text, match, new):
    return text[: match.start("text")] + new + text[match.end("text") :]


def method(name):
    return rf"(?:cb_{name}|\w+\.{name})"


def delete(pattern):
    def mutants(text, _):
        for match in statements(text, pattern):
            yield match, substitute(text, match, ";")

    return mutants


def duplicate(pattern):
    def mutants(text, _):
        for match in statements(text, pattern):
            yield match, substitute(text, match, "{" + match["text"] * 2 + "}")

    return mutants


def delete_only_call(pattern):
    """Delete a call if it is the only one with this name for its buffer."""

    def mutants(text, _):
        found = list(statements(text, pattern))
        buffers = collections.Counter(buffer_of(match["text"]) for match in found)
        for match in found:
            if buffers[buffer_of(match["text"])] == 1:
                yield match, substitute(text, match, ";")

    return mutants


def buffer_of(call):
    """Return the object of a method call, or the first argument of a function."""
    method = re.match(r"(\w+)\.\w+\s*\(", call)
    argument = re.search(rf"\(\s*({BUFFER})", call)
    return method[1] if method else argument[1] if argument else ""


def swap_inits(text, _):
    found = list(statements(text, INIT))
    for first, second in zip(found, found[1:]):
        if first["text"] != second["text"]:
            changed = substitute(text, second, first["text"])
            yield first, substitute(changed, first, second["text"])


def change_buffer(text, rng):
    """Replace the first buffer of an init with another buffer of the kernel."""
    names = sorted(set(BUFFER_USE.findall(text)))
    for match in statements(text, INIT):
        old = buffer_of(match["text"])
        others = [name for name in names if name != old]
        if old in names and others:
            new = match["text"].replace(old, rng.choice(others), 1)
            yield match, substitute(text, match, new)


def change_template(text, rng):
    """Replace a template argument of an init with another value of its type."""
    choices = {
        r"PoolType::\w+": ("PoolType::SUM", "PoolType::MAX"),
        r"ReduceDim::\w+": ("ReduceDim::REDUCE_ROW", "ReduceDim::REDUCE_COL"),
        r"BroadcastType::\w+": ("BroadcastType::COL", "BroadcastType::ROW"),
        r"EltwiseBinaryType::\w+": (
            "EltwiseBinaryType::ELWADD",
            "EltwiseBinaryType::ELWMUL",
        ),
        r"\btrue\b": ("false",),
        r"\bfalse\b": ("true",),
    }
    for match in statements(text, INIT):
        name, _, rest = match["text"].partition("(")
        for pattern, values in choices.items():
            old = re.search(pattern, name)
            if old:
                new = rng.choice([value for value in values if value != old[0]])
                changed = name[: old.start()] + new + name[old.end() :]
                yield match, substitute(text, match, f"{changed}({rest}")


def change_dst(text, _):
    """Replace the Dst index of an operation of the library with 16."""
    own = set(DEFINITION.findall(text))
    for match in statements(text, r"(?:\w+_tiles|copy_tile|reduce_tile)"):
        head, comma, last = match["text"].rpartition(",")
        if comma and re.match(r"\w+", head)[0] not in own:
            yield match, substitute(text, match, f"{head}, 16);")


def change_packed_dst(text, _):
    for match in statements(text, "pack_tile"):
        head, bracket, rest = match["text"].partition("(")
        others = rest.partition(",")
        yield match, substitute(text, match, f"{head}(16,{others[2]}")


def end_of_block(text, start):
    depth = 0
    for index in range(start, len(text)):
        depth += {"{": 1, "}": -1}.get(text[index], 0)
        if depth == 0:
            return index
    return len(text)


def move_out_of_loop(text, _):
    loops = [(m, end_of_block(text, m.end() - 1)) for m in LOOP.finditer(text)]
    for match in statements(text, INIT):
        around = [m for m, end in loops if m.end() <= match.start("text") < end]
        if around:
            start = around[-1].start()
            changed = substitute(text, match, ";")
            yield match, changed[:start] + match["text"] + changed[start:]


def move_into_loop(text, _):
    for match in statements(text, INIT):
        loop = LOOP.search(text, match.end("text"))
        if loop and "}" not in text[match.end("text") : loop.start()]:
            changed = text[: loop.end()] + match["text"] + text[loop.end() :]
            yield match, substitute(changed, match, ";")


SAME_CODE = frozenset({"same code"})
SAME_TRACE = frozenset({"same code", "same trace"})
Rule = collections.namedtuple("Rule", "mutants roles proof argument equivalent")
MIXED = random.Random("arguments")
RUNTIME_ARGUMENTS = [(value,) * 64 for value in (1, 2, 3)]
RUNTIME_ARGUMENTS += [tuple(MIXED.choices((0, 1, 2), k=64)) for _ in range(12)]
COMPUTE = ("unpack", "math")
RULES = {
    "delete init": Rule(delete(INIT), COMPUTE, "instructions", PROGRAMS, SAME_TRACE),
    "swap inits": Rule(swap_inits, COMPUTE, "instructions", PROGRAMS, SAME_TRACE),
    "init: other buffer": Rule(
        change_buffer, COMPUTE, "instructions", PROGRAMS, SAME_TRACE
    ),
    "init: other template": Rule(
        change_template, COMPUTE, "instructions", PROGRAMS, SAME_TRACE
    ),
    "init out of loop": Rule(
        move_out_of_loop, COMPUTE, "instructions", PROGRAMS, SAME_TRACE
    ),
    "init into loop": Rule(
        move_into_loop, COMPUTE, "instructions", PROGRAMS, SAME_TRACE
    ),
    "delete reconfiguration": Rule(
        delete(r"\w*reconfig\w*"), backends.ROLES, "configuration", FORMATS, SAME_TRACE
    ),
    "delete uninit": Rule(
        delete(r"\w*uninit\w*"), backends.ROLES, "configuration", FORMATS, SAME_CODE
    ),
    "duplicate uninit": Rule(
        duplicate(r"\w*uninit\w*"), backends.ROLES, "configuration", FORMATS, SAME_TRACE
    ),
    "delete acquire": Rule(
        delete("tile_regs_acquire"), ("math",), "code", SECTION, SAME_CODE
    ),
    "delete commit": Rule(
        delete("tile_regs_commit"), ("math",), "code", SECTION, SAME_CODE
    ),
    "delete wait": Rule(
        delete("tile_regs_wait"), ("pack",), "code", SECTION, SAME_CODE
    ),
    "delete release": Rule(
        delete("tile_regs_release"), ("pack",), "code", SECTION, SAME_CODE
    ),
    "duplicate acquire": Rule(
        duplicate("tile_regs_acquire"), ("math",), "", "", SAME_CODE
    ),
    "duplicate commit": Rule(
        duplicate("tile_regs_commit"), ("math",), "code", SECTION, SAME_CODE
    ),
    "delete the only wait_front": Rule(
        delete_only_call(method("wait_front")),
        ("unpack",),
        "not guarded",
        TILES,
        SAME_CODE,
    ),
    "delete the only reserve_back": Rule(
        delete_only_call(method("reserve_back")),
        ("pack",),
        "not guarded",
        TILES,
        SAME_CODE,
    ),
    "duplicate pop_front": Rule(
        duplicate(method("pop_front")), ("unpack",), "", "", SAME_CODE
    ),
    "duplicate push_back": Rule(
        duplicate(method("push_back")), ("pack",), "", "", SAME_CODE
    ),
    "Dst index 16": Rule(
        change_dst, ("math",), "code", "Dst has 16 tiles at most", SAME_CODE
    ),
    "packed Dst index 16": Rule(
        change_packed_dst, ("pack",), "code", "Dst has 16 tiles at most", SAME_CODE
    ),
}
LEVELS = ("same code", "same trace", "configuration", "instructions")


@dataclass(frozen=True)
class Observation:
    """The answer for one thread, and hashes of what SFPI GCC makes of it.

    `code` is None if the compiler rejects the kernel. `trace` and `inputs` are None if
    it cannot be interpreted. `inputs` leaves out the configuration. `ended` tells for
    each of the RUNTIME_ARGUMENTS whether the run came to an end. `unguarded` holds
    the buffers that are popped or pushed although their counters are never read. The
    hashes are only comparable between processes that were forked from the same parent.
    """

    answer: backends.Answer
    code: int | None = None
    trace: int | None = None
    inputs: int | None = None
    ended: tuple = ()
    unguarded: frozenset = frozenset()


class Campaign:
    """Compiles, interprets and checks variants of the kernels of a manifest."""

    def __init__(self, executable, metal, sfpi, work):
        self.metal, self.sfpi, self.work = Path(metal).resolve(), sfpi, work
        self.backend = backends.Backend(
            "contract", executable, self.metal, work, timeout=TIMEOUT
        )

    def observe(self, context, text):
        """Return an Observation of a context with another kernel text."""
        directory = Path(tempfile.mkdtemp(dir=self.work))
        try:
            log = self.write(context, text, directory)
            role = context["role"]
            answer = self.backend.check(context["arch"], log, role)
            try:
                linked = device_code.compile_role(log, role, self.sfpi)
            except device_code.CompileError:
                return Observation(answer)
            code = hash(repr(device_code.load_elf(linked)))
            runs = list(self.runs(context, linked))
            traces = [trace for trace in runs if trace]
            if not traces:
                return Observation(answer, code)
            executed = tuple(tuple(trace.executed) for trace in traces)
            inputs = tuple(tuple(entry[:2] for entry in run) for run in executed)
            unguarded = (trace.released - trace.waited for trace in traces)
            return Observation(
                answer,
                code,
                hash(executed),
                hash(inputs),
                tuple(trace is not None for trace in runs),
                frozenset().union(*unguarded),
            )
        finally:
            shutil.rmtree(directory)

    def reaches(self, context, text):
        """Whether a run comes to the mark in the text."""
        directory = Path(tempfile.mkdtemp(dir=self.work))
        try:
            log = self.write(context, text, directory)
            linked = device_code.compile_role(log, context["role"], self.sfpi)
            return any(
                event[0] == "mark"
                for trace in self.runs(context, linked)
                for event in (trace.events if trace else ())
            )
        except device_code.CompileError:
            return False
        finally:
            shutil.rmtree(directory)

    def runs(self, context, linked):
        """Yield the trace of the program for each of the RUNTIME_ARGUMENTS, or None."""
        for arguments in RUNTIME_ARGUMENTS:
            core = device_code.Processor(context["arch"], linked, arguments)
            try:
                yield core.run(context["role"])
            except device_code.ExecutionError:
                yield None

    def write(self, context, text, directory):
        """Copy the generated files of a context for another kernel text."""
        log = Path(context["log"]).read_text()
        original = OBJECT_DIRECTORY.search(log)[1]
        copied = directory / "kernel"
        shutil.copytree(original, copied)
        source = self.metal / context["source"]
        kernel = directory / "kernel.cpp"
        kernel.write_text(INCLUDE.sub(lambda m: absolute(m, source.parent), text))
        for path in copied.glob("chlkc_*.cpp"):
            generated = path.read_text()
            if str(source) not in generated:
                raise ValueError(f"{path.name} of {context['log']} has no {source}")
            path.write_text(generated.replace(str(source), str(kernel)))
        target = directory / "jit.log"
        target.write_text(log.replace(original, str(copied)))
        return target


def absolute(match, directory):
    path = directory / match[1]
    return f'#include "{path.resolve()}"' if path.is_file() else match[0]


def level(original, mutant):
    """Return the evidence for one role from two observations."""
    if original.code == mutant.code:
        return "same code"
    if original.trace is None or original.ended != mutant.ended:
        return "not interpreted"
    if original.trace == mutant.trace:
        return "same trace"
    return "configuration" if original.inputs == mutant.inputs else "instructions"


def is_proof(evidence, wanted):
    """Whether the evidence reaches the level that a rule asks for."""
    if wanted == "code":
        return evidence not in ("same code", "not reached")
    if wanted == "not guarded":
        return evidence == wanted
    known = wanted and evidence in LEVELS
    return bool(known) and LEVELS.index(evidence) >= LEVELS.index(wanted)


def reaction(original, mutant):
    """Return how the tool reacts to a mutant in one thread."""
    if mutant.outcome == "failed":
        return "timeout" if mutant.error.startswith("timeout") else "tool failure"
    if set(mutant.findings) - set(original.findings):
        return "found"
    verdicts = {mutant.result["properties"][name] for name in PROPERTIES}
    if any("violation" in verdict for verdict in verdicts):
        return "violated before"
    for verdict, name in (("incomplete", "unsupported"), ("undecided", "not decided")):
        if verdict in verdicts:
            return name
    changed = original.result["properties"] != mutant.result["properties"]
    return "not decided" if changed else "satisfied"


def collect_evidence(rule, originals, mutants):
    """Return the evidence by role, or None if a thread does not compile."""
    if any(mutant.code is None for mutant in mutants.values()):
        return None
    evidence = {role: level(originals[role], mutants[role]) for role in mutants}
    if rule.proof == "not guarded":
        for role in rule.roles:
            if mutants[role].unguarded - originals[role].unguarded:
                evidence[role] = "not guarded"
    return evidence


def judge(rule, evidence, originals, mutants):
    """Return (label, reactions) for a mutant from the results by role."""
    if evidence is None:
        return "compile failure", {}
    reactions = {
        role: reaction(originals[role].answer, mutants[role].answer) for role in mutants
    }
    if rule.equivalent.issuperset(evidence.values()):
        return "equivalent", reactions
    if any(is_proof(evidence[role], rule.proof) for role in rule.roles):
        return "invalid", reactions
    return "unknown", reactions


def verdict(label, rule, evidence, reactions):
    """Summarize the reactions of the threads to one class."""
    if label == "compile failure":
        return ""
    values = list(reactions.values())
    for worst in ("timeout", "tool failure", "found"):
        if worst in values:
            wrong = label == "equivalent" and worst == "found"
            return "false positive" if wrong else worst
    if label == "invalid":
        values = [
            reactions[role]
            for role in rule.roles
            if is_proof(evidence[role], rule.proof)
        ]
    for name in ("violated before", "unsupported", "not decided"):
        if name in values:
            return name
    return "satisfied"


def contexts_of(manifest, split):
    """Group the TTNN contexts of a split as {(arch, source): [{role: context}]}."""
    kernels = collections.defaultdict(dict)
    for context in json.loads(manifest.read_text()):
        if context["suite"] == "ttnn" and context["holdout"] == (split == "holdout"):
            key = context["arch"], context["source"], context["variant"]
            kernels[key][context["role"]] = context
    grouped = collections.defaultdict(list)
    for (arch, source, _), roles in sorted(kernels.items()):
        if len(roles) == len(backends.ROLES):
            grouped[arch, source].append(roles)
    return grouped


def mark(text, match):
    marked = f"{{{device_code.mark(1)} {match['text']}}}"
    return substitute(text, match, marked)


def draw(rule, name, arch, grouped, metal, seed, limit):
    """Yield up to `limit` mutants, evenly over the sources.

    A mutant is (source, variant, line, statement, text, original text with a mark).
    """
    rng = random.Random(f"{seed} {name} {arch}")
    queues = []
    for (found_arch, source), variants in grouped.items():
        if found_arch == arch:
            text = (Path(metal) / source).read_text()
            sites = [
                (source, variant, m, changed, mark(text, m))
                for variant in range(len(variants))
                for m, changed in rule.mutants(text, rng)
            ]
            rng.shuffle(sites)
            queues.append(sites)
    rng.shuffle(queues)
    while limit and any(queues):
        for sites in filter(None, queues):
            if limit:
                source, variant, match, *texts = sites.pop()
                line = match.string.count("\n", 0, match.start("text")) + 1
                yield source, variant, line, " ".join(match["text"].split()), *texts
                limit -= 1


def run(campaign, pool, args):
    """Yield one record for each mutant."""
    grouped = contexts_of(args.manifest, args.split)
    jobs = [
        (name, arch, *drawn)
        for name, rule in RULES.items()
        for arch in ("wh", "bh")
        for drawn in draw(
            rule, name, arch, grouped, campaign.metal, args.seed, args.limit
        )
    ]
    used = sorted({(arch, source, variant) for _, arch, source, variant, *_ in jobs})

    def observe(jobs):
        contexts = [grouped[arch, src][var][role] for arch, src, var, role, _ in jobs]
        return pool.map(campaign.observe, contexts, [job[-1] for job in jobs])

    texts = [(campaign.metal / source).read_text() for _, source, _ in used]
    roles = backends.ROLES
    first = [(*key, role, text) for key, text in zip(used, texts) for role in roles]
    second = [
        (arch, source, variant, role, text)
        for _, arch, source, variant, _, _, text, _ in jobs
        for role in roles
    ]
    originals = {job[:4]: seen for job, seen in zip(first, observe(first))}
    seen = observe(second)
    results = []
    for name, arch, source, variant, *_ in jobs:
        mutants = {role: next(seen) for role in roles}
        before = {role: originals[arch, source, variant, role] for role in roles}
        evidence = collect_evidence(RULES[name], before, mutants)
        results.append((before, mutants, evidence))
    check_reached(campaign, pool, grouped, jobs, [result[2] for result in results])
    for job, (before, mutants, evidence) in zip(jobs, results):
        name, arch, source, variant, line, statement, *_ = job
        label, reactions = judge(RULES[name], evidence, before, mutants)
        yield {
            "rule": name,
            "arch": arch,
            "source": source,
            "variant": grouped[arch, source][variant]["math"]["variant"],
            "line": line,
            "statement": statement,
            "label": label,
            "class": verdict(label, RULES[name], evidence, reactions),
            "evidence": evidence or {},
            "reactions": reactions,
            "errors": {
                role: mutant.answer.error
                for role, mutant in mutants.items()
                if mutant.answer.outcome == "failed"
            },
            "findings": {
                role: sorted(
                    set(mutants[role].answer.findings)
                    - set(before[role].answer.findings)
                )
                for role in roles
            },
        }


def check_reached(campaign, pool, grouped, jobs, evidence):
    """Replace "same trace" with "not reached" if no run comes to the statement."""
    unsure = [
        (found, role, grouped[arch, source][variant][role], marked)
        for (_, arch, source, variant, _, _, _, marked), found in zip(jobs, evidence)
        for role in found or ()
        if found[role] == "same trace"
    ]
    reached = pool.map(
        campaign.reaches, [job[2] for job in unsure], [job[3] for job in unsure]
    )
    for (found, role, *_), is_reached in zip(unsure, reached):
        if not is_reached:
            found[role] = "not reached"


def tests_too_little(records):
    """Return whether too many mutants do not compile to judge the tool."""
    uncompiled = sum(record["label"] == "compile failure" for record in records)
    return not records or uncompiled > MAX_UNCOMPILED * len(records)


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("manifest", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--executable", type=Path, required=True)
    parser.add_argument("--split", choices=("development", "holdout"))
    parser.add_argument("--metal", type=Path, default=os.getenv("TTKL_TT_METAL_ROOT"))
    parser.add_argument("--sfpi", type=Path, default=os.getenv("TTKL_SFPI_ROOT"))
    parser.add_argument("--jobs", type=int, default=min(16, os.cpu_count() or 1))
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--limit", type=int, default=2)
    args = parser.parse_args()
    if args.metal is None or args.sfpi is None:
        parser.error(
            "use --metal and --sfpi, or set TTKL_TT_METAL_ROOT, TTKL_SFPI_ROOT"
        )
    with tempfile.TemporaryDirectory() as work:
        campaign = Campaign(args.executable, args.metal, args.sfpi, work)
        with concurrent.futures.ProcessPoolExecutor(
            args.jobs, multiprocessing.get_context("fork")
        ) as pool:
            records = list(run(campaign, pool, args))
    args.out.write_text(json.dumps(records, indent=1) + "\n")
    counts = collections.Counter((r["rule"], r["label"], r["class"]) for r in records)
    for key, count in sorted(counts.items()):
        print(f"{count:5} {' | '.join(key)}")
    if tests_too_little(records):
        print("too many mutants do not compile, the result is invalid", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
