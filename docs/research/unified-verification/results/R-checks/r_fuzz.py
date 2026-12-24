"""Compare the static solver with the monitor on random window kernels.

usage: r_fuzz.py [--prototype DIR] [--files N] [--kernels N] [--seed N] [--opt=-O2]
       [--jobs N] [--out FILE] [--keep DIR]

Each file holds random kernels with loops, early exits, switches, masked and shifted
indices, tables, narrow and 64-bit values and opaque calls. A line is unsound when the
monitor reports it on some input and the solver has neither an open nor a violated state
there. Alarms count lines that are violated in every state and never reported on the
sampled inputs, so they include code that no sampled input reaches.
"""

import argparse
import concurrent.futures
import json
import random
import subprocess
from pathlib import Path

from r_build import PROTOTYPE, analyze, compare, scratch

INSTANCES = 3
RUNS = 1500


class Kernel:
    def __init__(self, rng):
        self.rng = rng
        self.lines = []
        self.variables = []
        self.count = 0
        self.depth = 1

    def emit(self, text):
        self.lines.append("    " * self.depth + text)

    def fresh(self, prefix="v"):
        self.count += 1
        return f"{prefix}{self.count}"

    def variable(self):
        return self.rng.choice(self.variables)

    def value(self, depth=0):
        rng = self.rng
        kind = rng.randrange(13 if depth < 2 else 3)
        if kind == 0:
            return str(rng.randrange(6)) + "u"
        if kind in (1, 2):
            return self.variable()
        if kind == 3:
            return f"input[{rng.randrange(16)}]"
        if kind == 4:
            return f"input[{self.value(depth + 1)} & 15]"
        if kind == 5:
            return f"({self.value(depth + 1)} & {rng.choice((1, 2, 3, 4))}u)"
        if kind == 6:
            return f"kTable{rng.randrange(3)}[{self.value(depth + 1)} & 3]"
        if kind == 7:
            condition = self.condition(depth + 1)
            left, right = self.value(depth + 1), self.value(depth + 1)
            return f"({condition} ? {left} : {right})"
        if kind == 8:
            operator = rng.choice(("+", "-", "*", "^", "|"))
            return f"({self.value(depth + 1)} {operator} {rng.randrange(1, 4)}u)"
        if kind == 9:
            narrow = f"static_cast<std::uint8_t>({self.value(depth + 1)})"
            return f"static_cast<std::uint32_t>({narrow})"
        if kind == 10:
            return f"static_cast<std::uint32_t>({self.value(depth + 1)} >> 1)"
        if kind == 11:
            shifted = f"static_cast<std::int32_t>({self.value(depth + 1)} << 30) >> 30"
            return f"static_cast<std::uint32_t>({shifted})"
        return f"({self.value(depth + 1)} + {self.variable()})"

    def index(self):
        rng = self.rng
        kind = rng.randrange(8)
        if kind < 4:
            return str(rng.randrange(INSTANCES)) + "u"
        if kind == 4:
            return f"({self.value(1)} & 1u)"
        if kind == 5:
            return f"(({self.value(1)} & 1u) + 1u)"
        if kind == 6:
            return f"(({self.value(1)} & 2u) >> 1)"
        return f"({self.condition(1)} ? 0u : 2u)"

    def condition(self, depth=0):
        rng = self.rng
        kind = rng.randrange(7 if depth < 2 else 4)
        if kind < 4:
            operator = rng.choice(("==", "!=", "<", ">", "<=", ">="))
            return f"({self.value(depth + 1)} {operator} {self.value(depth + 1)})"
        if kind == 4:
            wide = f"static_cast<std::uint64_t>({self.variable()})"
            wide = f"({wide} << {rng.choice((0, 31, 32))})"
            return (
                f"({wide} {rng.choice(('==', '!='))} {rng.choice((0, 1, 1 << 32))}ULL)"
            )
        operator = "&&" if kind == 5 else "||"
        return f"({self.condition(depth + 1)} {operator} {self.condition(depth + 1)})"

    def hook(self):
        rng = self.rng
        window = rng.choice(("ReadableTiles", "ReadableTiles", "WritableTiles"))
        kind = rng.choice(
            ("open", "open", "use", "use", "use", "cover", "close", "drop")
        )
        if kind == "drop":
            self.emit(f"H(window_drop<{window}>({self.index()}));")
        else:
            number = f"{rng.randrange(5)}u" if rng.random() < 0.6 else self.value(1)
            self.emit(f"H(window_{kind}<{window}>({self.index()}, {number}));")

    def block(self, budget, in_loop):
        saved = len(self.variables)
        self.depth += 1
        for _ in range(self.rng.randint(1, 4)):
            budget = self.statement(budget, in_loop)
        self.depth -= 1
        del self.variables[saved:]
        return budget

    def statement(self, budget, in_loop):
        rng = self.rng
        if budget <= 0:
            return 0
        kind = rng.randrange(20)
        if kind < 7:
            self.hook()
        elif kind < 9:
            name = self.fresh()
            self.emit(f"std::uint32_t {name}{{{self.value()}}};")
            self.variables.append(name)
        elif kind < 11:
            self.emit(f"{self.variable()} = {self.value()};")
        elif kind == 11:
            self.emit(f"{self.variable()} = next_value();")
        elif kind < 15:
            self.emit(f"if ({self.condition()}) {{")
            budget = self.block(budget - 1, in_loop)
            if rng.random() < 0.5:
                self.emit("} else {")
                budget = self.block(budget - 1, in_loop)
            self.emit("}")
        elif kind < 17 and self.depth < 4:
            counter = self.fresh("i")
            bound = rng.choice(("2", "3", "6", f"({self.variable()} & 7u)"))
            if rng.random() < 0.7:
                self.lines.append("#pragma clang loop unroll(disable)")
            self.emit(
                f"for (std::uint32_t {counter}{{0}}; "
                f"{counter} < {bound}; ++{counter}) {{"
            )
            alias = self.fresh()
            self.emit(f"    std::uint32_t {alias}{{{counter}}};")
            self.variables.append(alias)
            budget = self.block(budget - 1, True)
            self.emit("}")
            self.variables.remove(alias)
        elif kind == 17:
            leave = rng.choice(("break", "continue", "return")) if in_loop else "return"
            self.emit(f"if ({self.condition()}) {{ {leave}; }}")
        elif kind == 18:
            self.emit(f"switch ({self.value()} & 7u) {{")
            for case in rng.sample(range(6), rng.randint(1, 3)):
                self.emit(f"case {case}: {{")
                budget = self.block(budget - 1, False)
                self.emit("}" if rng.random() < 0.3 else "} break;")
            self.emit("default: break;")
            self.emit("}")
        else:
            self.hook()
        return budget - 1

    def build(self, name):
        for i in range(3):
            variable = self.fresh()
            self.emit(f"std::uint32_t {variable}{{input[{i}]}};")
            self.variables.append(variable)
        budget = 16
        while budget > 0:
            budget = self.statement(budget, False)
        return [f"KERNEL({name}) {{", *self.lines, "}", ""]


def generate(seed, kernels):
    rng = random.Random(seed)
    lines = [
        '#include "r_kernel.hpp"',
        "static constexpr std::uint32_t kTable0[]{0, 1, 2, 1};",
        "static constexpr std::uint8_t kTable1[]{3, 0, 255, 1};",
        "static constexpr std::uint32_t kTable2[]{2, 2, 2, 2};",
    ]
    names = [f"f{seed}_{i}" for i in range(kernels)]
    for name in names:
        lines += Kernel(rng).build(name)
    lines += [
        "#if defined(LLK_SAN_ENABLE)",
        'extern "C" {',
        "extern const std::uint32_t input[16] "
        '__attribute__((alias("mutable_input")));',
        "}",
        "#endif",
        '#include "r_main.hpp"',
        "#if defined(LLK_SAN_ENABLE)",
        "int main() {",
        '    std::printf("{");',
    ]
    for name in names:
        last = ", true" if name == names[-1] else ""
        lines.append(f'    Exercise("k_{name}", k_{name}, 5, {RUNS}{last});')
    lines += ['    std::printf("}\\n");', "}", "#endif", ""]
    return "\n".join(lines)


def check(job):
    prototype, seed, kernels, opt, keep = job
    source = scratch(prototype, f"fuzz{seed}.cpp")
    source.write_text(generate(seed, kernels))
    try:
        static, monitor = analyze(source, prototype, opt)
    except subprocess.CalledProcessError as error:
        return {"seed": seed, "error": (error.stderr or str(error))[-600:]}
    result = {
        "seed": seed,
        "sites": 0,
        "cleared": 0,
        "reported": 0,
        "unsound": [],
        "alarms": 0,
        "slowest": 0.0,
    }
    for kernel, entry in compare(static, monitor).items():
        lines = {}
        for site in static[kernel]["sites"]:
            if site["kind"] != 14:
                total = lines.setdefault(site["line"], [0, 0])
                total[0] += site["satisfied"]
                total[1] += site["violated"] + site["undecided"]
        result["sites"] += len(lines)
        result["cleared"] += sum(bad == 0 for _, bad in lines.values())
        result["reported"] += len(monitor[kernel]["reported"])
        result["alarms"] += len(entry["definite_but_not_observed"])
        result["slowest"] = max(result["slowest"], static[kernel]["seconds"])
        if entry["unsound"]:
            result["unsound"].append({"kernel": kernel, "lines": entry["unsound"]})
            if keep:
                (keep / source.name).write_text(source.read_text())
    for suffix in ("", f"{opt}.ll", f"{opt}.monitor"):
        source.with_name(source.stem + suffix if suffix else source.name).unlink()
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prototype", type=Path, default=PROTOTYPE)
    parser.add_argument("--files", type=int, default=60)
    parser.add_argument("--kernels", type=int, default=20)
    parser.add_argument("--seed", type=int, default=0)
    parser.add_argument("--opt", default="-O2")
    parser.add_argument("--jobs", type=int, default=6)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--keep", type=Path)
    args = parser.parse_args()
    prototype = args.prototype.resolve()
    if args.keep:
        args.keep.mkdir(parents=True, exist_ok=True)
    jobs = [
        (prototype, seed, args.kernels, args.opt, args.keep)
        for seed in range(args.seed, args.seed + args.files)
    ]
    analyze_first = check(jobs[0])
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        results = [analyze_first, *pool.map(check, jobs[1:])]
    good = [r for r in results if "error" not in r]
    summary = {
        "kernels": len(good) * args.kernels,
        "failed_files": len(results) - len(good),
        **{
            key: sum(r[key] for r in good)
            for key in ("sites", "cleared", "reported", "alarms")
        },
        "slowest_solve_seconds": max((r["slowest"] for r in good), default=0),
        "unsound_kernels": sum(len(r["unsound"]) for r in good),
        "unsound": [u for r in good for u in r["unsound"]],
        "errors": [r for r in results if "error" in r],
    }
    if args.out:
        args.out.write_text(json.dumps(summary, indent=1) + "\n")
    print(
        json.dumps({k: v for k, v in summary.items() if k not in ("unsound", "errors")})
    )
    for finding in summary["unsound"][:12]:
        print(json.dumps(finding))
    for error in summary["errors"][:2]:
        print(error["seed"], error["error"])


if __name__ == "__main__":
    main()
