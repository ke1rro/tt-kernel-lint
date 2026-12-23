"""Check B4. One rule text, two value domains. Random structured programs with loops are
explored completely in the concrete monitor semantics (all inputs, all iteration
counts) and compared with the partitioned static analysis."""

import argparse
import itertools
import json
import random
import sys
from collections import Counter, defaultdict, deque
from math import comb
from pathlib import Path

UNSET, UNKNOWN = "unset", "?"


def rule(domain, event, state, args):
    """The single rule text: only load, assign, reset, eq and Kleene conjunction."""
    op, param, snap, oper = state
    kind = event[0]
    if kind == "configure":
        return None, (op, param, snap, args[0])
    if kind == "init":
        return None, (domain.const(event[1]), args[0], args[1], oper)
    if kind == "havoc":
        return None, (op, param, snap, UNKNOWN)
    checks = [
        domain.eq(op, domain.const(event[1])),
        domain.eq(param, args[0]),
        domain.eq(snap, oper),
    ]
    verdict = "viol" if "viol" in checks else "unk" if "unk" in checks else "ok"
    return verdict, ((UNSET, param, snap, oper) if kind == "uninit" else state)


def monitor_eq(a, b):
    if UNKNOWN in (a, b):
        return "unk"
    return "ok" if a == b and a != UNSET else "viol"


class Monitor:
    const = staticmethod(lambda c: c)
    eq = staticmethod(monitor_eq)


class Static:
    """Values: unset, ?, ("c", k), ("s", ssa_name). `facts` maps an ssa name to a known
    value."""

    def __init__(self, facts, definitions, bug):
        self.facts, self.definitions, self.bug = facts, definitions, bug

    const = staticmethod(lambda c: ("c", c))

    def resolve(self, x):
        return ("c", self.facts[x[1]]) if x[0] == "s" and x[1] in self.facts else x

    def shape(self, x):
        return (
            ("not", self.definitions[x[1]])
            if x[0] == "s" and x[1] in self.definitions
            else x
        )

    def eq(self, a, b):
        if UNKNOWN in (a, b):
            return "ok" if self.bug == "unknown_is_ok" else "unk"
        if UNSET in (a, b):
            return "viol"
        a, b = self.resolve(a), self.resolve(b)
        if a == b or (self.bug == "structural_eq" and self.shape(a) == self.shape(b)):
            return "ok"
        return "viol" if a[0] == b[0] == "c" else "unk"


def random_program(rng):
    """Structured programs that start from a mostly valid setup, so that sites are not
    trivially violated."""
    blocks = [{"code": [], "end": ("ret",)}]
    sites = itertools.count()
    budget = [rng.randint(4, 11)]

    def operand():
        return rng.choice(["x", "x", "y", "y", "x", "y", 0, 1])

    def new_block():
        blocks.append({"code": [], "end": ("ret",)})
        return len(blocks) - 1

    def setup(code):
        shared, parameter = operand(), operand()
        code.append(("ev", ("configure",), next(sites), (shared,)))
        code.append(
            (
                "ev",
                ("init", "A" if rng.random() < 0.9 else "B"),
                next(sites),
                (parameter, shared if rng.random() < 0.8 else operand()),
            )
        )

    def simple(code):
        pick = rng.random()
        if pick < 0.24:
            code.append(("in", rng.choice("xy")))
        elif pick < 0.33:
            code.append(("not", rng.choice("xy"), rng.choice("xy")))
        elif pick < 0.40:
            code.append(("cpy", *rng.sample("xy", 2)))
        elif pick < 0.45:
            code.extend([("cpy", "t", "x"), ("cpy", "x", "y"), ("cpy", "y", "t")])
        elif pick < 0.50:
            code.append(("ev", ("configure",), next(sites), (operand(),)))
        elif pick < 0.62:
            setup(code)
        elif pick < 0.64:
            code.append(("ev", ("havoc",), next(sites), ()))
        else:
            kind = "uninit" if rng.random() < 0.06 else "execute"
            code.append(
                (
                    "ev",
                    (kind, "A" if rng.random() < 0.95 else "B"),
                    next(sites),
                    (operand(),),
                )
            )

    def emit(current, depth):
        for _ in range(rng.randint(1, 5)):
            if budget[0] <= 0:
                break
            budget[0] -= 1
            pick = rng.random()
            condition = rng.choice(["x", "y", None])
            if depth >= 3 or pick < 0.70:
                simple(blocks[current]["code"])
            elif pick < 0.85:
                then, other, after = new_block(), new_block(), new_block()
                blocks[current]["end"] = ("br", condition, then, other)
                blocks[emit(then, depth + 1)]["end"] = ("jmp", after)
                blocks[emit(other, depth + 1) if rng.random() < 0.6 else other][
                    "end"
                ] = ("jmp", after)
                current = after
            else:
                head, body, after = new_block(), new_block(), new_block()
                blocks[current]["end"] = ("jmp", head)
                blocks[head]["end"] = ("br", condition, body, after)
                blocks[emit(body, depth + 1)]["end"] = ("jmp", head)
                current = after
        return current

    for variable in "xy":
        if rng.random() < 0.7:
            blocks[0]["code"].append(("in", variable))
    setup(blocks[0]["code"])
    emit(0, 0)
    return blocks


def successors(end):
    return end[1:2] if end[0] == "jmp" else end[2:] if end[0] == "br" else ()


def explore_concrete(blocks):
    start = (0, 0, 0, (UNSET,) * 4)
    seen, queue, verdicts = {start}, deque([start]), defaultdict(set)
    while queue:
        block, x, y, state = queue.popleft()
        front = {(x, y, 0, state)}
        for instruction in blocks[block]["code"]:
            following = set()
            for x, y, t, fields in front:
                env = {"x": x, "y": y, "t": t}
                if instruction[0] == "ev":
                    _, event, site, args = instruction
                    verdict, fields = rule(
                        Monitor, event, fields, [env.get(a, a) for a in args]
                    )
                    if verdict:
                        verdicts[site].add(verdict)
                    following.add((x, y, t, fields))
                    continue
                values = (
                    (0, 1)
                    if instruction[0] == "in"
                    else (
                        (1 - env[instruction[2]],)
                        if instruction[0] == "not"
                        else (env.get(instruction[2], instruction[2]),)
                    )
                )
                for value in values:
                    env[instruction[1]] = value
                    following.add((env["x"], env["y"], env["t"], fields))
            front = following
        end = blocks[block]["end"]
        for x, y, _, fields in front:
            targets = successors(end)
            if end[0] == "br" and end[1] is not None:
                targets = [end[2] if {"x": x, "y": y}[end[1]] else end[3]]
            for target in targets:
                node = target, x, y, fields
                if node not in seen:
                    seen.add(node)
                    queue.append(node)
    return verdicts


def to_ssa(blocks):
    """Maximal SSA: a phi per variable at every block with two or more predecessors."""
    predecessors = defaultdict(list)
    for index, block in enumerate(blocks):
        for target in successors(block["end"]):
            predecessors[target].append(index)
    order, stack = [], [0]
    while stack:
        index = stack.pop()
        if index not in order:
            order.append(index)
            stack += successors(blocks[index]["end"])
    names, definitions, out_env, ssa = itertools.count(), {}, {}, {}
    for index in order:
        live = [p for p in predecessors[index] if p in order]
        phis, env = None, None
        if not live:
            env = {"x": ("c", 0), "y": ("c", 0), "t": ("c", 0)}
        elif len(live) > 1:
            phis = {v: f"{v}{next(names)}" for v in "xy"}
            env = {**{v: ("s", phis[v]) for v in "xy"}, "t": ("c", 0)}
        ssa[index] = {"phis": phis, "preds": live, "code": [], "end": None, "in": env}
    done = set()
    while len(done) < len(order):
        for index in order:
            node = ssa[index]
            if index in done or (node["in"] is None and node["preds"][0] not in done):
                continue
            env = dict(node["in"] or out_env[node["preds"][0]])
            for instruction in blocks[index]["code"]:
                if instruction[0] == "in":
                    name = f"i{next(names)}"
                    node["code"].append(("def", name))
                    env[instruction[1]] = ("s", name)
                elif instruction[0] == "not":
                    source = env[instruction[2]]
                    if source[0] == "c":
                        env[instruction[1]] = ("c", 1 - source[1])
                    else:
                        name = f"n{next(names)}"
                        definitions[name] = source[1]
                        node["code"].append(("def", name))
                        env[instruction[1]] = ("s", name)
                elif instruction[0] == "cpy":
                    env[instruction[1]] = env.get(instruction[2], ("c", instruction[2]))
                else:
                    node["code"].append(
                        (
                            "ev",
                            instruction[1],
                            instruction[2],
                            [env.get(a, ("c", a)) for a in instruction[3]],
                        )
                    )
            end = blocks[index]["end"]
            node["end"] = (
                ("br", env[end[1]] if end[1] else None, end[2], end[3])
                if end[0] == "br"
                else end
            )
            out_env[index] = env
            done.add(index)
    for node in ssa.values():
        if node["phis"]:
            node["incoming"] = {
                p: {node["phis"][v]: out_env[p][v] for v in "xy"} for p in node["preds"]
            }
    return ssa, definitions


def below(a, b):
    return all(q == UNKNOWN or p == q for p, q in zip(a[0], b[0])) and set(b[1]) <= set(
        a[1]
    )


def join(a, b):
    return tuple(p if p == q else UNKNOWN for p, q in zip(a[0], b[0])), tuple(
        sorted(set(a[1]) & set(b[1]))
    )


def maximal(cells):
    unique = list(dict.fromkeys(cells))
    return [c for c in unique if not any(c != d and below(c, d) for d in unique)]


def kill(cell, name, bug):
    fields, facts = cell
    if bug != "no_kill":
        fields = tuple(UNKNOWN if f == ("s", name) else f for f in fields)
    if bug != "no_fact_kill":
        facts = tuple(f for f in facts if f[0] != name)
    return fields, facts


def known_value(operand, facts):
    return operand[1] if operand[0] == "c" else dict(facts).get(operand[1])


def enter_sequentially(cell, phis):
    for target, source in phis.items():
        fields, facts = kill(cell, target, None)
        fields = tuple(
            ("s", target) if f == source and f[0] == "s" else f for f in fields
        )
        known = known_value(source, facts)
        cell = fields, (
            facts if known is None else tuple(sorted({*facts, (target, known)}))
        )
    return cell


def enter(cell, phis, bug):
    if bug == "sequential_phi":
        return enter_sequentially(cell, phis)
    fields, facts = cell
    renamed = {}
    for target, source in phis.items():
        if source[0] == "s":
            renamed.setdefault(source, ("s", target))

    def carry(value):
        redefined = value[0] == "s" and value[1] in phis and bug != "no_kill"
        return renamed.get(value, UNKNOWN if redefined else value)

    kept = {n: v for n, v in facts if n not in phis or bug == "no_fact_kill"}
    learned = {
        t: known_value(s, facts)
        for t, s in phis.items()
        if known_value(s, facts) is not None
    }
    return tuple(carry(f) for f in fields), tuple(sorted({**kept, **learned}.items()))


class Analysis:
    def __init__(self, blocks, cap, policy, bug=None, limit=3000):
        self.ssa, self.definitions = to_ssa(blocks)
        self.cap, self.policy, self.bug, self.limit = cap, policy, bug, limit
        self.changes, self.processed, self.terminated = Counter(), 0, True
        self.cells = defaultdict(list)
        self.collapsed = set()
        self.most_facts = Counter()
        self.solve()

    def exceeds_bound(self):
        """Lemma check: changes at a point never exceed the bound proved for the policy,
        with h = fields + facts."""

        def limit(index):
            height = 4 + self.most_facts[index]
            size = min(self.cap, 40)
            return (
                size + height + 1
                if self.policy == "budget"
                else comb(height + size + 1, size)
            )

        return any(count > limit(index) for index, count in self.changes.items())

    def bound(self, index, cells):
        cells = maximal(cells)
        self.most_facts[index] = max(
            [self.most_facts[index], *(len(facts) for _, facts in cells)]
        )
        full = len(cells) > self.cap or (
            self.policy == "budget" and self.changes[index] >= self.cap
        )
        if self.policy in ("sticky", "budget") and (index in self.collapsed or full):
            self.collapsed.add(index)
            while len(cells) > 1:
                cells = maximal([join(cells[0], cells[1]), *cells[2:]])
            return cells
        if self.bug == "drop_at_cap":
            return cells[: self.cap]
        while len(cells) > self.cap:
            cells = sorted(cells, key=repr)
            cells = maximal([join(cells[0], cells[1]), *cells[2:]])
        return cells

    def run_block(self, index, cell, verdicts=None):
        node = self.ssa[index]
        fields, facts = cell
        for instruction in node["code"]:
            if instruction[0] == "def":
                fields, facts = kill((fields, facts), instruction[1], self.bug)
                continue
            _, event, site, args = instruction
            if event[0] == "havoc" and self.bug == "havoc_is_identity":
                continue
            verdict, fields = rule(
                Static(dict(facts), self.definitions, self.bug), event, fields, args
            )
            if verdict and verdicts is not None:
                verdicts[site].add(verdict)
        end = node["end"]
        if end[0] != "br":
            return [(target, (fields, facts)) for target in successors(end)]
        condition, targets = end[1], ((end[2], 1), (end[3], 0))
        if condition is None:
            return [(t, (fields, facts)) for t, _ in targets]
        known = known_value(condition, facts)
        learn = {} if condition[0] == "c" else {condition[1]: None}
        return [
            (
                t,
                (
                    fields,
                    tuple(sorted({**dict(facts), **{n: v for n in learn}}.items())),
                ),
            )
            for t, v in targets
            if known is None or known == v
        ]

    def deliver(self, source, target, cell):
        node = self.ssa[target]
        return enter(cell, node["incoming"][source], self.bug) if node["phis"] else cell

    def solve(self):
        self.cells[0] = [((UNSET,) * 4, ())]
        if self.policy == "recompute":
            self.solve_by_recomputation()
            return
        work = deque([0])
        while work:
            index = work.popleft()
            for cell in list(self.cells[index]):
                self.processed += 1
                for target, out in self.run_block(index, cell):
                    updated = self.bound(
                        target, [*self.cells[target], self.deliver(index, target, out)]
                    )
                    if set(updated) == set(self.cells[target]):
                        continue
                    self.cells[target] = updated
                    self.changes[target] += 1
                    if self.changes[target] > self.limit:
                        self.terminated = False
                        return
                    if target not in work:
                        work.append(target)

    def solve_by_recomputation(self):
        entry = list(self.cells[0])
        seen = set()
        while True:
            fresh = defaultdict(list, {0: entry})
            for index, cells in self.cells.items():
                for cell in cells:
                    for target, out in self.run_block(index, cell):
                        fresh[target].append(self.deliver(index, target, out))
            fresh = {i: sorted(self.bound(i, c), key=repr) for i, c in fresh.items()}
            if fresh == dict(self.cells):
                return
            image = repr(sorted(fresh.items()))
            if image in seen:
                self.terminated = False
                return
            seen.add(image)
            self.cells = defaultdict(list, fresh)

    def verdicts(self):
        result = defaultdict(set)
        for index, cells in self.cells.items():
            for cell in cells:
                self.run_block(index, cell, result)
        return result


def site_verdict(found):
    return (
        "unreached" if not found else next(iter(found)) if len(found) == 1 else "mixed"
    )


def compare(static, concrete, counts):
    """Returns the violated clause of the consistency theorem, if any."""
    for site in sorted(concrete.keys() | static.keys()):
        abstract, real = static.get(site, set()), concrete.get(site, set())
        verdict = site_verdict(abstract)
        if real and not abstract:
            return "site reached but not analysed", site
        if not real:
            counts["sites that no run reaches"] += 1
            counts["definite violation at a site that no run reaches"] += (
                verdict == "viol"
            )
            continue
        counts[f"static {verdict} / monitor {'+'.join(sorted(real))}"] += 1
        if verdict in ("ok", "viol") and real != {verdict}:
            return f"static {verdict} but monitor {sorted(real)}", site
        counts["some partition violated, no run violates"] += (
            "viol" in abstract and "viol" not in real
        )
    return None


def longest_chain(fields, values, cap):
    """Longest strictly increasing chain of antichains with at most `cap` elements, by
    exhaustive search."""
    elements = list(itertools.product([UNKNOWN, *range(values)], repeat=fields))

    def under(a, b):
        return all(q == UNKNOWN or p == q for p, q in zip(a, b))

    antichains = [
        c
        for size in range(cap + 1)
        for c in itertools.combinations(elements, size)
        if not any(under(a, b) or under(b, a) for a, b in itertools.combinations(c, 2))
    ]
    above = {
        c: [
            d
            for d in antichains
            if c != d and all(any(under(a, b) for b in d) for a in c)
        ]
        for c in antichains
    }
    length = {}

    def depth(c):
        if c not in length:
            length[c] = 1 + max((depth(d) for d in above[c]), default=0)
        return length[c]

    return {
        "fields": fields,
        "values": values,
        "cap": cap,
        "antichains": len(antichains),
        "longest_chain": depth(()),
        "bound C(h+k+1,k)": comb(fields + cap + 1, cap),
    }


def size_of(blocks):
    return sum(len(b["code"]) + 1 for b in blocks)


def soundness(seed, programs, configurations):
    result = {}
    for name, cap, policy, bug in configurations:
        rng, counts, failures, first = random.Random(seed), Counter(), 0, None
        most_changes = nonterminating = beyond_bound = 0
        divergent = None
        for _ in range(programs):
            blocks = random_program(rng)
            analysis = Analysis(blocks, cap, policy, bug)
            most_changes = max([most_changes, *analysis.changes.values()])
            beyond_bound += policy != "recompute" and analysis.exceeds_bound()
            if not analysis.terminated:
                nonterminating += 1
                if divergent is None or size_of(blocks) < size_of(divergent):
                    divergent = blocks
                continue
            problem = compare(analysis.verdicts(), explore_concrete(blocks), counts)
            if problem:
                failures += 1
                if first is None or size_of(blocks) < first["size"]:
                    first = {
                        "size": size_of(blocks),
                        "clause": problem[0],
                        "site": problem[1],
                        "program": blocks,
                    }
        result[name] = {
            "programs": programs,
            "theorem_violations": failures,
            "most_changes_at_a_point": most_changes,
            "points_beyond_proved_bound": beyond_bound,
            "nonterminating": nonterminating,
            "sites": dict(sorted(counts.items())),
            "smallest_counterexample": first,
            "smallest_nonterminating_program": divergent,
        }
        print(name, failures, most_changes, nonterminating, file=sys.stderr)
    return result


def cap_effect(seed, programs):
    counts, example, flips = Counter(), None, 0
    rng = random.Random(seed)
    for _ in range(programs):
        blocks = random_program(rng)
        full = Analysis(blocks, 10**6, "accumulate").verdicts()
        for policy in ("accumulate", "sticky"):
            capped = Analysis(blocks, 2, policy).verdicts()
            for site in full.keys() | capped.keys():
                a, b = full.get(site, set()), capped.get(site, set())
                before, after = site_verdict(a), site_verdict(b)
                counts[f"{policy}: {before} -> {after}"] += before != after
                flips += {before, after} == {"ok", "viol"}
                if "viol" in b and "viol" not in a and a:
                    counts[
                        f"{policy}: partition-level violation created by the cap"
                    ] += 1
                    if example is None or size_of(blocks) < example["size"]:
                        example = {
                            "size": size_of(blocks),
                            "site": site,
                            "policy": policy,
                            "uncapped": sorted(a),
                            "capped": sorted(b),
                            "program": blocks,
                        }
    return {
        "programs": programs,
        "ok_viol_flips": flips,
        "site_changes": {k: v for k, v in sorted(counts.items()) if v},
        "smallest_created_violation": example,
    }


def event(kind, site, *args):
    return (
        "ev",
        (kind, "A") if kind in ("init", "execute", "uninit") else (kind,),
        site,
        args,
    )


STALE_DERIVED_VALUE = [
    {
        "code": [("in", "x"), event("configure", 0, 0), event("init", 1, 0, 0)],
        "end": ("jmp", 1),
    },
    {"code": [], "end": ("br", None, 2, 3)},
    {
        "code": [
            ("in", "x"),
            ("not", "y", "x"),
            event("execute", 2, "y"),
            ("not", "t", "x"),
            event("init", 3, "t", 0),
        ],
        "end": ("jmp", 1),
    },
    {"code": [], "end": ("ret",)},
]
CORRELATED_BRANCHES = [
    {
        "code": [("in", "x"), event("configure", 0, 0), event("init", 1, 0, 0)],
        "end": ("br", "x", 1, 2),
    },
    {"code": [("cpy", "y", 1)], "end": ("jmp", 6)},
    {"code": [("cpy", "y", 0)], "end": ("br", None, 3, 4)},
    {"code": [], "end": ("jmp", 5)},
    {"code": [event("configure", 2, 1)], "end": ("jmp", 5)},
    {"code": [], "end": ("jmp", 6)},
    {"code": [event("configure", 3, 0)], "end": ("br", "x", 7, 8)},
    {"code": [event("init", 4, 1, 0)], "end": ("jmp", 9)},
    {"code": [event("init", 5, 0, 0)], "end": ("jmp", 9)},
    {"code": [], "end": ("br", "y", 10, 11)},
    {"code": [event("execute", 6, 1)], "end": ("ret",)},
    {"code": [event("execute", 7, 0)], "end": ("ret",)},
]


def directed():
    """Hand-written programs for effects that random programs rarely reach."""

    def show(found):
        return {site: sorted(v) for site, v in sorted(found.items())}

    unlimited = 10**6
    return {
        "stale derived value": {
            "program": STALE_DERIVED_VALUE,
            "monitor": show(explore_concrete(STALE_DERIVED_VALUE)),
            "name equality": show(
                Analysis(STALE_DERIVED_VALUE, unlimited, "accumulate").verdicts()
            ),
            "structural equality": show(
                Analysis(
                    STALE_DERIVED_VALUE, unlimited, "accumulate", "structural_eq"
                ).verdicts()
            ),
        },
        "correlated branches at the cap": {
            "program": CORRELATED_BRANCHES,
            "monitor": show(explore_concrete(CORRELATED_BRANCHES)),
            "no cap": show(
                Analysis(CORRELATED_BRANCHES, unlimited, "accumulate").verdicts()
            ),
            "cap 2 sticky": show(Analysis(CORRELATED_BRANCHES, 2, "sticky").verdicts()),
            "cap 1": show(Analysis(CORRELATED_BRANCHES, 1, "accumulate").verdicts()),
        },
    }


def single_step():
    """Exhaustive homomorphism check on one event: every abstract state, valuation,
    concretization and argument."""
    symbols, values = ("v", "w"), (0, 1)
    abstract = [
        UNSET,
        UNKNOWN,
        *(("c", c) for c in values),
        *(("s", s) for s in symbols),
    ]
    ops = [UNSET, UNKNOWN, ("c", "A"), ("c", "B")]
    events = (
        (("configure",), 1),
        (("init", "A"), 2),
        (("execute", "A"), 1),
        (("uninit", "A"), 1),
        (("havoc",), 0),
    )
    checked = bad = 0
    for valuation in itertools.product(values, repeat=2):
        rho = dict(zip(symbols, valuation))

        def gamma(x, universe=values):
            if x == UNKNOWN:
                return (UNSET, UNKNOWN, *universe)
            return (UNSET,) if x == UNSET else (x[1] if x[0] == "c" else rho[x[1]],)

        for facts in ({}, {"v": rho["v"]}, dict(rho)):
            domain = Static(facts, {}, None)
            for state in itertools.product(ops, abstract, abstract, abstract):
                worlds = list(
                    itertools.product(
                        gamma(state[0], ("A", "B")), *(gamma(x) for x in state[1:])
                    )
                )
                for event, arity in events:
                    for args in itertools.product(abstract[2:], repeat=arity):
                        verdict, after = rule(domain, event, state, args)
                        for world in worlds:
                            real, real_after = rule(
                                Monitor, event, world, [gamma(a)[0] for a in args]
                            )
                            checked += 1
                            inside = all(
                                r in gamma(a, ("A", "B") if i == 0 else values)
                                for i, (r, a) in enumerate(zip(real_after, after))
                            )
                            bad += not inside or (
                                verdict in ("ok", "viol") and real != verdict
                            )
    return {"cases": checked, "violations": bad}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--programs", type=int, default=20000)
    parser.add_argument("--seed", type=int, default=20261223)
    parser.add_argument("--out", required=True)
    args = parser.parse_args()
    unlimited = 10**6
    configurations = [
        ("correct, no cap", unlimited, "accumulate", None),
        ("correct, cap 1", 1, "accumulate", None),
        ("correct, cap 2 accumulate", 2, "accumulate", None),
        ("correct, cap 2 sticky", 2, "sticky", None),
        ("correct, cap 4 sticky", 4, "sticky", None),
        ("correct, budget 4", 4, "budget", None),
    ]
    configurations += [
        (f"mutant {bug}", unlimited, "accumulate", bug)
        for bug in (
            "no_kill",
            "no_fact_kill",
            "sequential_phi",
            "structural_eq",
            "unknown_is_ok",
            "havoc_is_identity",
        )
    ]
    configurations += [
        ("mutant drop_at_cap 2", 2, "accumulate", "drop_at_cap"),
        ("recompute with cap 2, no accumulation", 2, "recompute", None),
    ]
    output = {
        "seed": args.seed,
        "single_step": single_step(),
        "directed": directed(),
        "consistency": soundness(args.seed, args.programs, configurations),
        "cap": cap_effect(args.seed, args.programs),
        "chain_lemma": [
            longest_chain(*shape)
            for shape in (
                (1, 3, 1),
                (2, 2, 1),
                (2, 2, 2),
                (3, 1, 2),
                (3, 2, 2),
                (3, 1, 3),
            )
        ],
        "bounds_at_a_point_for_height_8": {
            str(k): {
                "cap on size C(h+k+1,k)": comb(9 + k, k),
                "cap on insertions k+h+1": k + 9,
            }
            for k in (1, 2, 4, 8)
        },
    }
    Path(args.out).write_text(json.dumps(output, indent=1) + "\n")


if __name__ == "__main__":
    main()
