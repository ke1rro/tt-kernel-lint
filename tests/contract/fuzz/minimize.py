"""Shrink a generated kernel while the tool gives the same kind of wrong answer."""

import collections
import re

import fuzz
import generate
import oracle

Failure = collections.namedtuple("Failure", "role property found rules findings")


def failures(statements, configuration, answers):
    """Return the set of failures of a kernel, without lines and concrete values."""
    _, lines = generate.render(statements)
    broken = fuzz.describe(statements, configuration, lines)
    result = set()
    for role, name, _, _, found in fuzz.classify(statements, configuration, answers):
        rules = {entry[2] for entry in broken if entry[:2] == [role, name]}
        kinds = {re.sub(r"\[\d+\]|=\S+", "", text) for text in answers[role].findings}
        if found in ("tool failure", "timeout"):
            kinds = {answers[role].error.split("\n")[0]}
        for rule in rules or {""}:
            result.add(Failure(role, name, found, rule, tuple(sorted(kinds))))
    return result


def matches(failure, others):
    """Whether one of `others` is the same failure with the same or fewer findings."""
    return any(
        other[:4] == failure[:4]
        and set(other.findings) <= set(failure.findings)
        and bool(other.findings) == bool(failure.findings)
        for other in others
    )


def without(statements, paths, prefix=()):
    """Return the kernel without the statements at `paths`, and without empty blocks."""
    result = []
    for index, statement in enumerate(statements):
        path = prefix + (index,)
        if path in paths:
            continue
        if statement[0] == "loop":
            body = without(statement[2], paths, path)
            if body:
                result.append((*statement[:2], body))
        elif statement[0] == "outline":
            body = without(statement[1], paths, path)
            if body:
                result.append(("outline", body))
        elif statement[0] == "if":
            blocks = [without(statement[2 + i], paths, path + (i,)) for i in (0, 1)]
            if any(blocks):
                result.append((*statement[:2], *blocks))
        else:
            result.append(statement)
    return result


def simpler(statements):
    """Yield kernels with one loop or branch replaced by its content or a constant."""
    for path, statement in generate.walk(statements):
        if statement[0] == "loop":
            yield generate.replace(statements, path, statement[2])
            if statement[1] not in (1, 2):
                yield generate.replace(statements, path, [("loop", 2, statement[2])])
        elif statement[0] == "if":
            yield generate.replace(statements, path, statement[2])
            yield generate.replace(statements, path, statement[3])
        elif statement[0] == "outline":
            yield generate.replace(statements, path, statement[1])


def candidates(statements, size):
    """Yield kernels with `size` neighbouring calls removed."""
    calls = [p for p, s in generate.walk(statements) if s[0] not in generate.BLOCKS]
    for start in range(0, len(calls), size):
        yield without(statements, set(calls[start : start + size]))


def rules(statements, configuration):
    """Return the broken and the undecided rules of a kernel without their places."""
    verdicts = oracle.judge(statements, configuration)
    return {
        (role, name, rule)
        for part in (verdicts.broken, verdicts.unknown)
        for (role, name), entries in part.items()
        for _, rule in entries
    }


def minimize(checker, pool, statements, configuration, failure):
    """Return a smaller kernel with the same failure.

    No single call, loop or branch can be removed from the result without losing the
    failure or breaking another rule. A rule that the given kernel keeps is also kept by
    the result, so that a valid kernel stays valid. `pool` runs the checks of one round
    in parallel.
    """

    allowed = rules(statements, configuration)

    def fails(kernel):
        text, _ = generate.render(kernel)
        answers = checker.answer(text, configuration, (failure.role,))
        return matches(failure, failures(kernel, configuration, answers))

    def reduced(kernels):
        kernels = [k for k in kernels if k and rules(k, configuration) <= allowed]
        for kernel, same in zip(kernels, pool.map(fails, kernels)):
            if same:
                return kernel
        return None

    size = max(1, sum(1 for _ in generate.walk(statements)) // 2)
    while True:
        smaller = reduced(candidates(statements, size))
        if smaller is None and size == 1:
            smaller = reduced(simpler(statements))
            if smaller is None:
                return statements
        if smaller is None:
            size = max(1, size // 2)
        else:
            statements = smaller
