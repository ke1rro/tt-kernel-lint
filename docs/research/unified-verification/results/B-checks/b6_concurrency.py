"""Check B6. Threads that communicate through counters, explored completely and compared
with the lemmas of B-concurrency.md. Actions: ("wait", c, n) blocks until counter c
>= n, ("take", c, n) also subtracts n, ("give", c, n) adds n, ("equal", c, n) blocks
until c == n, ("poll", c, n, k) skips k actions if c < n, ("read", x), ("write", x).
A circular buffer of capacity C is a pair of counters: free pages (initially C) and
available pages (initially 0)."""

import argparse
import itertools
import json
import random
from collections import Counter
from math import gcd
from pathlib import Path


def step(system, state, thread):
    """Successor state, or None if the thread is finished or blocked."""
    positions, values = state
    actions = system["threads"][thread]
    if positions[thread] == len(actions):
        return None
    kind, target, *rest = actions[positions[thread]]
    level = values.get(target, 0) if kind not in ("read", "write") else 0
    if (
        kind in ("wait", "take")
        and level < rest[0]
        or kind == "equal"
        and level != rest[0]
    ):
        return None
    skipped = rest[1] if kind == "poll" and level < rest[0] else 0
    if kind in ("take", "give"):
        values = {**values, target: level + (rest[0] if kind == "give" else -rest[0])}
    advanced = min(positions[thread] + 1 + skipped, len(actions))
    return positions[:thread] + (advanced,) + positions[thread + 1 :], values


def frozen(state):
    return state[0], tuple(sorted(state[1].items()))


def initial(system):
    return (0,) * len(system["threads"]), dict(system["counters"])


def finished(system, state):
    return all(p == len(t) for p, t in zip(state[0], system["threads"]))


def next_access(system, state, thread):
    position, actions = state[0][thread], system["threads"][thread]
    return (
        actions[position][:2]
        if position < len(actions) and actions[position][0] in ("read", "write")
        else None
    )


def explore(system):
    """All terminal states and all pairs of conflicting accesses that are simultaneously
    next."""
    threads = range(len(system["threads"]))
    start = initial(system)
    seen, frontier, terminals, races = {frozen(start)}, [start], {}, set()
    while frontier:
        state = frontier.pop()
        accesses = [(t, a) for t in threads if (a := next_access(system, state, t))]
        races |= {
            ((s, state[0][s]), (t, state[0][t]))
            for (s, a), (t, b) in itertools.combinations(accesses, 2)
            if a[1] == b[1] and "write" in (a[0], b[0])
        }
        moves = [m for t in threads if (m := step(system, state, t))]
        if not moves:
            terminals[frozen(state)] = finished(system, state)
        for move in moves:
            if frozen(move) not in seen:
                seen.add(frozen(move))
                frontier.append(move)
    return {"states": len(seen), "terminals": terminals, "races": races}


def greedy(system, order=None):
    """One maximal run. Returns the final state."""
    state = initial(system)
    threads = order or range(len(system["threads"]))
    moved = True
    while moved:
        moved = False
        for thread in threads:
            while following := step(system, state, thread):
                state, moved = following, True
    return state


def event_graph(system):
    """Direct predecessors of every event, or None in the list when a wait has no
    matching give."""
    gives = {}
    for thread, actions in enumerate(system["threads"]):
        for index, action in enumerate(actions):
            if action[0] == "give":
                total = gives.setdefault(action[1], [])
                total.append(
                    ((total[-1][0] if total else 0) + action[2], (thread, index))
                )
    before = {}
    for thread, actions in enumerate(system["threads"]):
        taken = Counter()
        for index, action in enumerate(actions):
            links = [(thread, index - 1)] if index else []
            if action[0] in ("wait", "take"):
                need = (
                    taken[action[1]] + action[2] - system["counters"].get(action[1], 0)
                )
                if need > 0:
                    links.append(
                        next(
                            (
                                e
                                for total, e in gives.get(action[1], [])
                                if total >= need
                            ),
                            None,
                        )
                    )
                if action[0] == "take":
                    taken[action[1]] += action[2]
            before[(thread, index)] = links
    return before


def ancestors(before):
    """Executable events with their complete sets of predecessors."""
    known, progress = {}, True
    while progress:
        progress = False
        for event, links in before.items():
            if event not in known and all(link in known for link in links):
                known[event] = (
                    frozenset().union(*(known[link] | {link} for link in links))
                    if links
                    else frozenset()
                )
                progress = True
    return known


def predicted_races(system, known):
    accesses = sorted(
        e for e in known if system["threads"][e[0]][e[1]][0] in ("read", "write")
    )
    found = set()
    for first, second in itertools.combinations(accesses, 2):
        (kind_a, place_a), (kind_b, place_b) = (
            system["threads"][t][i] for t, i in (first, second)
        )
        if (
            first[0] != second[0]
            and place_a == place_b
            and "write" in (kind_a, kind_b)
            and first not in known[second]
            and second not in known[first]
        ):
            found.add((first, second))
    return found


def random_system(rng, owners_per_counter=1, extra=()):
    size = rng.randint(2, 4)
    counters, threads = {}, [[] for _ in range(size)]
    pool = [[] for _ in range(size)]
    for index in range(rng.randint(1, 4)):
        name = f"c{index}"
        giver, *owners = rng.sample(range(size), min(size, 1 + owners_per_counter))
        counters[name] = rng.randint(0, 2)
        pool[giver] += [("give", name)] * 2
        for owner in owners:
            pool[owner] += [("wait", name), ("take", name), ("take", name)] + [
                (kind, name) for kind in extra
            ]
    for thread in range(size):
        for _ in range(rng.randint(1, 5)):
            if pool[thread] and rng.random() < 0.75:
                kind, name = rng.choice(pool[thread])
                amount = rng.randint(1, 2)
                threads[thread].append(
                    (kind, name, amount, 1) if kind == "poll" else (kind, name, amount)
                )
            else:
                threads[thread].append(
                    (rng.choice(("read", "write")), rng.choice("xy"))
                )
    return {"counters": counters, "threads": threads}


def confluence(rng, count):
    wrong = Counter()
    seen = Counter()
    for _ in range(count):
        system = random_system(rng)
        full = explore(system)
        known = ancestors(event_graph(system))
        complete = len(known) == sum(map(len, system["threads"]))
        seen["complete" if complete else "deadlock"] += 1
        seen["with race"] += bool(full["races"])
        wrong["more than one terminal state"] += len(full["terminals"]) != 1
        wrong["greedy final state differs"] += (
            frozen(greedy(system)) not in full["terminals"]
        )
        wrong["graph verdict differs"] += complete != all(full["terminals"].values())
        wrong["graph races differ"] += predicted_races(system, known) != full["races"]
    return {"systems": count, "population": dict(seen), "failures": dict(wrong)}


def outside_hypotheses(rng, count):
    """Drop one hypothesis at a time and count systems where one run no longer decides
    for all runs."""
    result = {}
    for name, owners, extra in (
        ("two threads take from one counter", 2, ()),
        ("wait for equality", 1, ("equal",)),
        ("non-blocking poll", 1, ("poll",)),
    ):
        misleading, smallest = 0, None
        for _ in range(count):
            system = random_system(rng, owners, extra)
            outcomes = set(explore(system)["terminals"].values())
            if len(outcomes) == 2:
                misleading += 1
                if smallest is None or sum(map(len, system["threads"])) < sum(
                    map(len, smallest["threads"])
                ):
                    smallest = system
        result[name] = {
            "systems": count,
            "deadlock depends on schedule": misleading,
            "smallest": smallest,
        }
    return result


def completes(system):
    return finished(system, greedy(system))


def repeated(system, times):
    return {
        "counters": system["counters"],
        "threads": [t * times for t in system["threads"]],
    }


def balanced_body(rng):
    """A random loop body in which every counter is given exactly as much as it is
    taken."""
    size = rng.randint(2, 4)
    counters, threads = {}, [[] for _ in range(size)]
    for index in range(rng.randint(1, 4)):
        giver, owner = rng.sample(range(size), 2)
        name, total = f"c{index}", rng.randint(1, 4)
        counters[name] = rng.randint(0, 3)
        for thread, kind in ((giver, "give"), (owner, "take")):
            left = total
            while left:
                amount = rng.randint(1, left)
                threads[thread].append((kind, name, amount))
                left -= amount
        if rng.random() < 0.3:
            threads[owner].append(("wait", name, rng.randint(1, 3)))
    for actions in threads:
        rng.shuffle(actions)
    return {"counters": counters, "threads": threads}


def periodic(rng, count, most=5):
    seen, failures = Counter(), 0
    for _ in range(count):
        body = balanced_body(rng)
        verdicts = {completes(repeated(body, n)) for n in range(1, most + 1)}
        failures += len(verdicts) != 1
        seen["complete" if completes(body) else "deadlock"] += 1
    unbalanced = {"counters": {"c": 3}, "threads": [[("take", "c", 1)], []]}
    return {
        "bodies": count,
        "iterations": f"1..{most}",
        "population": dict(seen),
        "failures": failures,
        "unbalanced body": {n: completes(repeated(unbalanced, n)) for n in range(1, 6)},
    }


def lockstep(rng, count):
    """Threads are projections of one statement list. Compare source-order execution
    with the free run."""
    seen = Counter()
    for _ in range(count):
        body = random_system(rng)
        source = [(t, a) for t, actions in enumerate(body["threads"]) for a in actions]
        rng.shuffle(source)
        system = {
            "counters": body["counters"],
            "threads": [
                [a for t, a in source if t == k] for k in range(len(body["threads"]))
            ],
        }
        state = initial(system)
        for thread, _ in source:
            state = state and step(system, state, thread)
        source = "completes" if state else "blocks"
        free = "completes" if completes(system) else "deadlocks"
        seen[f"source order {source}, free run {free}"] += 1
    return {"systems": count, "outcomes": dict(seen)}


def channel(name, capacity):
    return {f"{name}.free": capacity, f"{name}.full": 0}


def push(name, amount):
    return [
        ("wait", f"{name}.free", amount),
        ("take", f"{name}.free", amount),
        ("give", f"{name}.full", amount),
    ]


def pop(name, amount):
    return [
        ("wait", f"{name}.full", amount),
        ("take", f"{name}.full", amount),
        ("give", f"{name}.free", amount),
    ]


def merged(rng, sequences):
    """Random interleaving that keeps the order inside each sequence."""
    labels = [i for i, sequence in enumerate(sequences) for _ in sequence]
    rng.shuffle(labels)
    streams = [iter(sequence) for sequence in sequences]
    return [action for label in labels for action in next(streams[label])]


def network(rng, links, slack):
    """Every link moves a common multiple of its two rates. A thread may hold pages of
    one link while it uses another."""
    size = 1 + max(max(link) for link in links)
    counters, work = {}, [[] for _ in range(size)]
    for index, (source, target) in enumerate(links):
        produced, consumed = rng.randint(1, 4), rng.randint(1, 4)
        shared = gcd(produced, consumed)
        total = produced * consumed // shared * rng.randint(1, 2)
        counters |= channel(
            f"b{index}", max(produced, consumed, produced + consumed - shared - slack)
        )
        for thread, operation, amount in (
            (source, push, produced),
            (target, pop, consumed),
        ):
            actions = operation(f"b{index}", amount)
            work[thread].append([actions[:1], actions[1:]] * (total // amount))
    return {
        "counters": counters,
        "threads": [merged(rng, sequences) for sequences in work],
    }


def tree_networks(rng, count):
    result = {}
    for name, closed, slack in (
        ("tree, capacity m+n-gcd", False, 0),
        ("tree, capacity one less", False, 1),
        ("one extra link", True, 0),
    ):
        stuck = 0
        for _ in range(count):
            size = rng.randint(2, 5)
            links = [
                (p, c) if rng.random() < 0.5 else (c, p)
                for c in range(1, size)
                for p in [rng.randrange(c)]
            ]
            if closed:
                links.append(
                    rng.choice(links)
                    if size == 2 or rng.random() < 0.5
                    else tuple(rng.sample(range(size), 2))
                )
            stuck += not completes(network(rng, links, slack))
        result[name] = {"networks": count, "deadlocks": stuck}
    tight = Counter()
    for produced, consumed in itertools.product(range(1, 9), repeat=2):
        shared = gcd(produced, consumed)
        rounds = produced * consumed // shared
        for capacity in range(max(produced, consumed), produced + consumed + 1):
            system = {
                "counters": channel("b", capacity),
                "threads": [
                    push("b", produced) * (rounds // produced),
                    pop("b", consumed) * (rounds // consumed),
                ],
            }
            tight[completes(system) != (capacity >= produced + consumed - shared)] += 1
    parallel = {
        "counters": channel("a", 1) | channel("b", 1),
        "threads": [
            push("a", 1) * 2 + push("b", 1) * 2,
            (pop("b", 1) + pop("a", 1)) * 2,
        ],
    }
    return result | {
        "single link: capacity bound is exact": {
            "cases": sum(tight.values()),
            "failures": tight[True],
        },
        "parallel links": {"system": parallel, "completes": completes(parallel)},
    }


def split_threads(rng, system, depth):
    """Divide each thread into a RISC and a coprocessor thread joined by an instruction
    queue of the given depth."""
    counters, threads, side = dict(system["counters"]), [], {}
    for index, actions in enumerate(system["threads"]):
        free, full = f"q{index}.free", f"q{index}.full"
        counters |= {free: depth, full: 0}
        risc, coprocessor = [], []
        for action in actions:
            place = (index, action[1], action[0] == "give")
            if side.setdefault(place, rng.random() < 0.5):
                risc.append(action)
            else:
                risc += [("take", free, 1), ("give", full, 1)]
                coprocessor += [("take", full, 1), action, ("give", free, 1)]
        threads += [risc, coprocessor]
    return {"counters": counters, "threads": threads}


def asynchronous(rng, count):
    seen = Counter()
    for _ in range(count):
        fused = random_system(rng)
        split = split_threads(rng, fused, rng.randint(1, 3))
        fused_events, split_events = (ancestors(event_graph(s)) for s in (fused, split))
        fused_done, split_done = (
            len(e) == sum(map(len, s["threads"]))
            for e, s in ((fused_events, fused), (split_events, split))
        )
        seen["fused completes, split deadlocks"] += fused_done and not split_done
        seen["fused deadlocks, split completes"] += split_done and not fused_done
        if fused_done:
            seen["fused completes"] += 1
            seen["race only in split model"] += not predicted_races(
                fused, fused_events
            ) and bool(predicted_races(split, split_events))
    return {"systems": count, "outcomes": dict(seen)}


def destination_register(sections, banks, flip=True, release_early=False, packs=None):
    """MATH writes and PACK reads a bank inside their sections. The counter limit equals
    the number of banks."""
    bank = (lambda i: f"bank{i % banks}") if flip else (lambda i: "bank0")
    math = [
        a
        for i in range(sections)
        for a in (
            ("wait", "s.free", 1),
            ("write", bank(i)),
            ("take", "s.free", 1),
            ("give", "s.full", 1),
        )
    ]
    pack = [
        a
        for i in range(sections if packs is None else packs)
        for a in (
            [
                ("wait", "s.full", 1),
                ("take", "s.full", 1),
                ("give", "s.free", 1),
                ("read", bank(i)),
            ]
            if release_early
            else [
                ("wait", "s.full", 1),
                ("read", bank(i)),
                ("take", "s.full", 1),
                ("give", "s.free", 1),
            ]
        )
    ]
    return {"counters": {"s.free": banks, "s.full": 0}, "threads": [math, pack]}


def destination_checks():
    def verdict(system):
        full = explore(system)
        return {
            "races": len(full["races"]),
            "always completes": all(full["terminals"].values()),
            "states": full["states"],
        }

    leftover = destination_register(3, 2, packs=2)
    leftover["threads"][0].append(("wait", "s.free", 2))
    matched = destination_register(3, 2)
    matched["threads"][0].append(("wait", "s.free", 2))
    return {
        "SyncHalf": verdict(destination_register(6, 2)),
        "SyncFull": verdict(destination_register(6, 1)),
        "SyncHalf without bank flip": verdict(destination_register(6, 2, flip=False)),
        "release before pack": verdict(destination_register(6, 2, release_early=True)),
        "init after equal sections": verdict(matched),
        "init after one unpacked section": verdict(leftover),
    }


def pipeline(read_barrier=True, write_barrier=True, second_push=True):
    """Same transactions as docs/pipeline.py. Publishing reads the slot, releasing it
    writes the slot."""
    reader = [("give", "r1.issued", 1), ("give", "r2.issued", 1)]
    reader += [("wait", "r1.done", 1), ("wait", "r2.done", 1)] * read_barrier
    reader += [("read", "slot0"), ("give", "cb0", 1)] + [
        ("read", "slot1"),
        ("give", "cb1", 1),
    ] * second_push
    compute = [
        ("wait", "cb0", 1),
        ("wait", "cb1", 1),
        ("give", "cb16", 1),
        ("take", "cb0", 1),
        ("take", "cb1", 1),
    ]
    writer = [("wait", "cb16", 1), ("give", "w.issued", 1)] + [
        ("wait", "w.done", 1)
    ] * write_barrier
    writer += [("write", "slot16"), ("take", "cb16", 1)]
    network_threads = [
        [
            ("take", f"r{i}.issued", 1),
            ("write", f"slot{i - 1}"),
            ("give", f"r{i}.done", 1),
        ]
        for i in (1, 2)
    ]
    network_threads += [
        [("take", "w.issued", 1), ("read", "slot16"), ("give", "w.done", 1)]
    ]
    return {"counters": {}, "threads": [reader, compute, writer, *network_threads]}


def pipeline_checks():
    result = {}
    for name, system in (
        ("correct", pipeline()),
        ("no read barrier", pipeline(read_barrier=False)),
        ("no write barrier", pipeline(write_barrier=False)),
        ("missing push", pipeline(second_push=False)),
    ):
        known = ancestors(event_graph(system))
        full = explore(system)
        result[name] = {
            "events": sum(map(len, system["threads"])),
            "states explored": full["states"],
            "races from one graph": len(predicted_races(system, known)),
            "races explored": len(full["races"]),
            "kernel threads complete": all(
                greedy(system)[0][t] == len(system["threads"][t]) for t in range(3)
            ),
        }
    return result


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--seed", type=int, default=20261223)
    parser.add_argument("--systems", type=int, default=20000)
    parser.add_argument("--out", required=True)
    args = parser.parse_args()
    rng = random.Random(args.seed)
    output = {
        "seed": args.seed,
        "confluence": confluence(rng, args.systems),
        "outside_hypotheses": outside_hypotheses(rng, args.systems),
        "periodic": periodic(rng, args.systems),
        "lockstep": lockstep(rng, args.systems),
        "networks": tree_networks(rng, args.systems),
        "instruction_queue": asynchronous(rng, args.systems),
        "destination_register": destination_checks(),
        "pipeline": pipeline_checks(),
    }
    Path(args.out).write_text(json.dumps(output, indent=1) + "\n")
    print(json.dumps(output, indent=1))


if __name__ == "__main__":
    main()
