"""Check B3. Exhaustive small-model checks for the independent-attribute abstraction,
GEN/KEEP and bit-matrix eligibility, guard exactness, sweep counts, credit functions,
and property-indexed environments."""

import argparse
import itertools
import json
import random
from pathlib import Path


def subsets(items):
    return itertools.chain.from_iterable(
        itertools.combinations(items, n) for n in range(len(items) + 1)
    )


def closure(points):
    return set(
        itertools.product(*({p[i] for p in points} for i in range(len(points[0]))))
    )


def is_rectangle(points):
    return not points or len(closure(list(points))) == len(points)


def edges_of(accepting, states):
    """Unary input facts whose cylinder lies inside the accepting set."""
    return {
        (i, v)
        for i in range(len(states[0]))
        for v in {s[i] for s in states}
        if all(s in accepting for s in states if s[i] == v)
    }


def classify(accepting, own, value, states):
    """Decision procedure of section 7 for one output fact (own, value)."""
    if len(accepting) == len(states):
        return "gen"
    if not accepting:
        return "kill"
    if accepting == {s for s in states if s[own] == value}:
        return "keep"
    if is_rectangle([s for s in states if s not in accepting]):
        return "matrix"
    return "correlated"


def marginal_exactness(sizes):
    states = list(itertools.product(*(range(n) for n in sizes)))
    nonempty = [set(c) for c in subsets(states) if c]
    closed = [closure(list(c)) for c in nonempty]
    disagreements = {"characterization": 0, "edge form": 0, "gen/keep": 0}
    counts = {}
    for chosen in subsets(states):
        accepting = set(chosen)
        exact = all(
            not (big & accepting) or small & accepting
            for small, big in zip(nonempty, closed)
        )
        rectangle = is_rectangle([s for s in states if s not in accepting])
        disagreements["characterization"] += exact != rectangle
        edges = edges_of(accepting, states)
        by_edges = accepting == {s for s in states if any(s[i] == v for i, v in edges)}
        disagreements["edge form"] += exact != by_edges
        for own in range(len(sizes)):
            for value in range(sizes[own]):
                kind = classify(accepting, own, value, states)
                counts[kind] = counts.get(kind, 0) + 1
                has_gen_keep = any(
                    all(
                        bool(small & accepting)
                        == (g or (k and any(s[own] == value for s in small)))
                        for small in nonempty
                    )
                    for g in (False, True)
                    for k in (False, True)
                )
                disagreements["gen/keep"] += has_gen_keep != (
                    kind in ("gen", "kill", "keep")
                )
                disagreements["gen/keep"] += exact != (kind != "correlated")
    return {
        "sizes": sizes,
        "output_facts_checked": 2 ** len(states),
        "classes": counts,
        "disagreements": disagreements,
    }


def guard_exactness(sizes):
    states = list(itertools.product(*(range(n) for n in sizes)))
    nonempty = [set(c) for c in subsets(states) if c]
    closed = [closure(list(c)) for c in nonempty]
    wrong = {"possible": 0, "definite": 0}
    for chosen in subsets(states):
        required = set(chosen)
        bad = set(states) - required
        possible = all(
            bool(c & bad) == bool(big & bad) for c, big in zip(nonempty, closed)
        )
        definite = all((c <= bad) == (big <= bad) for c, big in zip(nonempty, closed))
        wrong["possible"] += possible != is_rectangle(list(required))
        wrong["definite"] += definite != is_rectangle(list(bad))
    return {
        "sizes": sizes,
        "requirements_checked": 2 ** len(states),
        "disagreements": wrong,
    }


def marginals(points, width):
    return [sorted({p[i] for p in points}) for i in range(width)]


def named_examples():
    """State (a, b). Each entry shows exact marginals after the event against the
    marginal analysis."""
    relations = {
        "copy a into b": lambda s: [(s[0], s[0])],
        "swap a and b": lambda s: [(s[1], s[0])],
        "flip a": lambda s: [(1 - s[0], s[1])],
        "correlated havoc a = b": lambda s: [(0, 0), (1, 1)],
        "if a = 0 then b := 1": lambda s: [(s[0], 1 if s[0] == 0 else s[1])],
        "assume a = 0": lambda s: [s] if s[0] == 0 else [],
        "b := a and b": lambda s: [(s[0], s[0] & s[1])],
    }
    states = list(itertools.product((0, 1), repeat=2))
    result = {}
    for name, relation in relations.items():
        losses = []
        for chosen in subsets(states):
            if not chosen:
                continue
            exact = [t for s in chosen for t in relation(s)]
            wide = [t for s in closure(list(chosen)) for t in relation(s)]
            if marginals(exact, 2) != marginals(wide, 2):
                losses.append(
                    {
                        "before": chosen,
                        "exact": marginals(exact, 2),
                        "independent": marginals(wide, 2),
                    }
                )
        kinds = {
            f"{'ab'[own]}={value}": classify(
                {s for s in states if any(t[own] == value for t in relation(s))},
                own,
                value,
                states,
            )
            for own in (0, 1)
            for value in (0, 1)
        }
        result[name] = {
            "output_facts": kinds,
            "first_loss": losses[0] if losses else None,
        }
    return result


def random_graph(rng, size):
    edges = {(i, i + 1) for i in range(size - 1)}
    edges |= {
        (rng.randrange(size), rng.randrange(1, size))
        for _ in range(rng.randint(1, size))
    }
    return sorted(edges)


def reverse_postorder(size, edges):
    order, seen = [], set()

    def visit(node):
        seen.add(node)
        for source, target in edges:
            if source == node and target not in seen:
                visit(target)
        order.append(node)

    visit(0)
    return order[::-1]


def loop_connectedness(size, edges, position):
    best = 0

    def walk(node, visited, retreating):
        nonlocal best
        best = max(best, retreating)
        for source, target in edges:
            if source == node and target not in visited:
                walk(
                    target,
                    visited | {target},
                    retreating + (position[target] <= position[node]),
                )

    for start in range(size):
        walk(start, {start}, 0)
    return best


def sweeps(order, edges, transfers, compose, join, identity):
    out, count = {}, 0
    while True:
        count += 1
        changed = False
        for node in order:
            incoming = [out[p] for p, t in edges if t == node and p in out] + (
                [identity] if node == 0 else []
            )
            if not incoming:
                continue
            value = incoming[0]
            for other in incoming[1:]:
                value = join(value, other)
            value = compose(value, transfers[node])
            if out.get(node) != value:
                out[node], changed = value, True
        if not changed:
            return count


def sweep_counts(seed, graphs, bits):
    rng = random.Random(seed)
    full = (1 << bits) - 1
    worst_excess, beyond, most = -99, 0, 0
    for _ in range(graphs):
        size = rng.randint(3, 7)
        edges = random_graph(rng, size)
        order = reverse_postorder(size, edges)
        position = {n: i for i, n in enumerate(order)}
        transfers = {
            n: (rng.getrandbits(bits) & rng.getrandbits(bits), rng.getrandbits(bits))
            for n in range(size)
        }
        used = sweeps(
            order,
            edges,
            transfers,
            lambda f, g: (g[0] | (g[1] & f[0]), g[1] & f[1]),
            lambda f, g: (f[0] | g[0], f[1] | g[1]),
            (0, full),
        )
        limit = loop_connectedness(size, edges, position) + 2
        beyond += used > limit
        worst_excess, most = max(worst_excess, used - limit), max(most, used)
    rotation = {}
    for period in (2, 3, 5, 8, 16):
        shift = frozenset((i, (i + 1) % period) for i in range(period))
        same = frozenset((i, i) for i in range(period))
        rotation[period] = sweeps(
            [0, 1, 2],
            [(0, 1), (1, 1), (1, 2)],
            {0: same, 1: shift, 2: same},
            lambda f, g: frozenset((a, c) for a, b in f for x, c in g if b == x),
            lambda f, g: f | g,
            same,
        )
    return {
        "graphs": graphs,
        "gen_keep_sweeps_beyond_d_plus_2": beyond,
        "largest_sweeps_minus_bound": worst_excess,
        "most_sweeps": most,
        "rotation_loop_sweeps_by_period": rotation,
    }


def credits(limit=7):
    """f(l) = max(l + a, b) on lower bounds of available pages. Join of facts is min."""
    functions = [(a, b) for a in range(-3, 4) for b in range(0, 5)]
    points = range(limit)

    def apply(f, x):
        return max(x + f[0], f[1])

    composition = distribution = unsound_join = 0
    lossy = None
    for f, g in itertools.product(functions, repeat=2):
        composed = (f[0] + g[0], max(f[1] + g[0], g[1]))
        joined = (min(f[0], g[0]), min(f[1], g[1]))
        for x in points:
            composition += apply(composed, x) != apply(g, apply(f, x))
            exact = min(apply(f, x), apply(g, x))
            unsound_join += apply(joined, x) > exact
            if lossy is None and apply(joined, x) < exact:
                lossy = {
                    "f": f,
                    "g": g,
                    "joined": joined,
                    "at": x,
                    "exact": exact,
                    "summary": apply(joined, x),
                }
            distribution += any(
                apply(f, min(x, y)) != min(apply(f, x), apply(f, y)) for y in points
            )
    return {
        "function_pairs": len(functions) ** 2,
        "composition_errors": composition,
        "distributivity_errors": distribution,
        "unsound_joins": unsound_join,
        "smallest_lossy_join": lossy,
    }


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--seed", type=int, default=20261223)
    parser.add_argument("--graphs", type=int, default=20000)
    parser.add_argument("--out", required=True)
    args = parser.parse_args()
    output = {
        "marginal_exactness": [
            marginal_exactness(s) for s in ((2, 2), (2, 3), (2, 2, 2), (3, 3))
        ],
        "guard_exactness": [
            guard_exactness(s) for s in ((2, 2), (2, 3), (2, 2, 2), (3, 3))
        ],
        "named_examples": named_examples(),
        "sweeps": sweep_counts(args.seed, args.graphs, 6),
        "credits": credits(),
    }
    Path(args.out).write_text(json.dumps(output, indent=1) + "\n")
    print(json.dumps(output))


if __name__ == "__main__":
    main()
