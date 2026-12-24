"""Generate valid kernels, break one rule in them, and write them as C++."""

import random

import oracle

INPUTS = (0, 1, 2, 3)
OUTPUTS = (16, 17)
ARGUMENTS = ("n0", "n1")
FORMATTING = ("format", "format_a", "format_b", "format_from")
PACK_FORMATTING = ("pack_format", "pack_format_from", "pack_init")
CONFIGURING = ("init", "sfpu_init", "uninit", *FORMATTING, *PACK_FORMATTING)
TARGETS = (
    ("unpack", "configuration", "program"),
    ("math", "shared-registers", None),
    ("math", "configuration", "program"),
    ("unpack", "configuration", "format"),
    ("math", "windows", "dst index"),
    ("pack", "configuration", "format"),
    ("math", "shared-registers", None),
    ("unpack", "windows", None),
    ("pack", "configuration", "mask"),
    ("math", "windows", "dst not acquired"),
    ("pack", "windows", None),
    ("math", "shared-registers", "slot"),
    ("math", "shared-registers", "address6"),
    ("math", "configuration", "zero flag"),
    ("math", "windows", "section not closed"),
    ("pack", "windows", "section not closed"),
    ("pack", "configuration", "layout"),
)
MUTATIONS_PER_KERNEL = 150
BLOCKS = ("loop", "if", "outline")
HEADERS = (
    "common",
    "compute_kernel_api",
    "eltwise_binary",
    "bcast",
    "tile_move_copy",
    "matmul",
    "reduce",
    "transpose",
    "pack",
    "reconfig_data_format",
)
CALLS = {
    "startup": "compute_kernel_hw_startup({}, {}, {})",
    "uninit": "reduce_uninit()",
    "format": "reconfig_data_format({}, {})",
    "format_a": "reconfig_data_format_srca({})",
    "format_b": "reconfig_data_format_srcb({})",
    "format_from": "reconfig_data_format({}, {}, {}, {})",
    "pack_format": "pack_reconfig_data_format({})",
    "pack_format_from": "pack_reconfig_data_format({}, {})",
    "pack_init": "pack_init({})",
    "acquire": "tile_regs_acquire()",
    "commit": "tile_regs_commit()",
    "wait": "tile_regs_wait()",
    "release": "tile_regs_release()",
    "wait_front": "cb_wait_front({}, {})",
    "pop_front": "cb_pop_front({}, {})",
    "reserve_back": "cb_reserve_back({}, {})",
    "push_back": "cb_push_back({}, {})",
    "pack": "pack_tile({}, {})",
}


def code_of(statement):
    """Return the C++ statement of a call."""
    kind, *values = statement
    if kind == "text":
        return values[0]
    if kind in ("sfpu_init", "sfpu"):
        return oracle.EFFECTS["calls"][values[0]][1 if kind == "sfpu_init" else 2]
    if kind in ("init", "run"):
        operation = oracle.OPERATIONS[values[0]]
        names = dict(zip(("a", "b", "i", "j", "dst"), values[1:]))
        text = operation.init if kind == "init" else operation.run
        return text.format(**names) + ";"
    return CALLS[kind].format(*values) + ";"


def render(statements):
    """Return the kernel as C++, and a map from the path of a statement to its line."""
    lines = [f'#include "api/compute/{name}.h"' for name in HEADERS]
    names = used_operations(statements)
    lines += sorted(
        {f'#include "{oracle.EFFECTS["calls"][name][0]}"' for name in names}
    )
    positions = {}
    functions = {}
    for path, statement in walk(statements):
        if statement[0] == "outline":
            functions[path] = f"part{len(functions)}"
            lines.append(f"__attribute__((noinline)) void {functions[path]}() {{")
            for index, inner in enumerate(statement[1]):
                lines.append(code_of(inner))
                positions[(*path, index)] = len(lines)
            lines.append("}")
    lines.append("void kernel_main() {")
    for index, name in enumerate(ARGUMENTS):
        if name in oracle.argument_names(statements):
            lines.append(f"const uint32_t {name} = get_arg_val<uint32_t>({index});")

    def write(block, prefix):
        for index, statement in enumerate(block):
            path = prefix + (index,)
            if statement[0] == "loop":
                name = f"i{len(prefix)}"
                head = f"for (uint32_t {name} = 0; {name} < {statement[1]}; ++{name})"
                lines.append(head + " {")
                write(statement[2], path)
            elif statement[0] == "if":
                lines.append(f"if ({statement[1]} != 0) {{")
                write(statement[2], path + (0,))
                lines.append("} else {")
                write(statement[3], path + (1,))
            elif statement[0] == "outline":
                lines.append(f"{functions[path]}();")
                continue
            else:
                lines.append(code_of(statement))
                positions[path] = len(lines)
                continue
            lines.append("}")

    write(statements, ())
    return "\n".join([*lines, "}", ""]), positions


def used_operations(statements):
    """Return the names of the SFPU operations of a kernel."""
    found = set()
    for path, statement in walk(statements):
        if statement[0].startswith("sfpu"):
            found.add(statement[1])
    return found


def walk(statements, prefix=()):
    """Yield (path, statement) for all statements, outer ones first."""
    for index, statement in enumerate(statements):
        path = prefix + (index,)
        yield path, statement
        if statement[0] == "loop":
            yield from walk(statement[2], path)
        elif statement[0] == "outline":
            yield from walk(statement[1], path)
        elif statement[0] == "if":
            yield from walk(statement[2], path + (0,))
            yield from walk(statement[3], path + (1,))


def replace(statements, path, new):
    """Return the kernel with the statement at `path` replaced by the list `new`."""
    index, *rest = path
    if not rest:
        return statements[:index] + new + statements[index + 1 :]
    outer = statements[index]
    if outer[0] == "loop":
        changed = (*outer[:2], replace(outer[2], rest, new))
    elif outer[0] == "outline":
        changed = ("outline", replace(outer[1], rest, new))
    else:
        blocks = list(outer[2:])
        blocks[rest[0]] = replace(blocks[rest[0]], rest[1:], new)
        changed = (*outer[:2], *blocks)
    return statements[:index] + [changed] + statements[index + 1 :]


def sfpu_operations(configuration):
    """Return the SFPU operations that run on the math thread."""
    return sorted(n for n in oracle.EFFECTS[configuration] if "packthread" not in n)


def formatting(name, a, b):
    """Return the call that sets the formats of the sources that an operation uses."""
    buffers = {"a": a, "b": b}
    first, second = oracle.OPERATIONS[name].sources
    if second == "-":
        return "format_a", buffers[first]
    if first == "-":
        return "format_b", buffers[second]
    return "format", buffers[first], buffers[second]


def section(rng, operations, a, b, tiles, out, configuration):
    """Return one use of Dst: the calls between acquire and release, with buffers."""
    single = len(operations) == 1
    body = [("wait_front", buffer, tiles) for buffer in (a, b)] + [("acquire",)]
    if not single:
        body.append(formatting(operations[0], a, b))
    for name in operations:
        if not single:
            body.append(("init", name, a, b))
        body += [("run", name, a, b, tile, tile, tile) for tile in range(tiles)]
    chosen = rng.choices(sfpu_operations(configuration), k=rng.randint(0, 3))
    for name in chosen:
        body += [("sfpu_init", name), ("sfpu", name)]
    body += [("commit",), ("wait",), ("reserve_back", out, tiles)]
    body += [("pack", tile, out) for tile in range(tiles)]
    body += [("push_back", out, tiles), ("release",)]
    body += [("pop_front", buffer, tiles) for buffer in (a, b)]
    return body


def mixed_phase(rng):
    """Return one use of Dst that packs a reduced tile, and then an ordinary one."""
    reductions = [name for name, op in oracle.OPERATIONS.items() if op.mask]
    ordinary = rng.choice(sorted(set(oracle.OPERATIONS) - set(reductions)))
    a, b = rng.sample(INPUTS, 2)
    out = rng.choice(OUTPUTS)
    tiles = rng.sample(range(oracle.DST_TILES), 2)
    body = [("pack_format", out), ("reserve_back", out, 2)]
    body += [("wait_front", buffer, 1) for buffer in (a, b)] + [("acquire",)]
    for name, tile in zip((ordinary, rng.choice(sorted(reductions))), tiles):
        body += [formatting(name, a, b), ("init", name, a, b)]
        body.append(("run", name, a, b, 0, 0, tile))
    body += [("commit",), ("wait",), ("pack", tiles[1], out), ("uninit",)]
    body += [("pack", tiles[0], out), ("release",), ("push_back", out, 2)]
    body += [("pop_front", buffer, 1) for buffer in (a, b)]
    return [("loop", rng.choice((1, 2, *ARGUMENTS)), body)]


def set_packer(rng, out):
    """Return calls that prepare the packer for a buffer."""
    if rng.random() < 0.7:
        return [("pack_format", out)]
    if rng.random() < 0.5:
        return [("pack_format", out), ("pack_init", out)]
    return [("pack_init", rng.choice(OUTPUTS)), ("pack_format", out)]


def phase(rng, configuration):
    """Return statements that configure everything they need and undo what they must."""
    if rng.random() < 0.1:
        return mixed_phase(rng)
    a, b = rng.sample(INPUTS, 2)
    out, tiles = rng.choice(OUTPUTS), rng.choice((1, 1, 2, 4))
    first = rng.choice(sorted(oracle.OPERATIONS))
    operations = [first]
    if first == "copy" and rng.random() < 0.6:
        operations.append(rng.choice(("add", "sub", "mul")) + "_reuse_srcb")
    body = section(rng, operations, a, b, tiles, out, configuration)
    before = [formatting(first, a, b), *set_packer(rng, out)]
    if len(operations) == 1:
        init = "init", first, a, b
        before.append(("outline", [init]) if rng.random() < 0.1 else init)
    if rng.random() < 0.3:
        body = before + body
        before = []
    count = rng.choice((1, 2, 3, *ARGUMENTS))
    result = before + [("loop", count, body)]
    return result + [("uninit",)] if oracle.OPERATIONS[first].mask else result


def with_old_operand(rng, statement):
    """Return the form of a reconfiguration that names the previous operands."""
    old = rng.choice(INPUTS), rng.choice(INPUTS)
    if statement[0] == "format":
        return "format_from", old[0], statement[1], old[1], statement[2]
    if statement[0] == "pack_format":
        return "pack_format_from", rng.choice(OUTPUTS), statement[1]
    return statement


def is_valid(statements, configuration):
    """Whether no rule is broken and none is unknown."""
    verdicts = oracle.judge(statements, configuration)
    return not verdicts.broken and not verdicts.unknown


def simplify(rng, statements, configuration):
    """Remove configuring statements that are not needed, most of the time."""
    paths = [path for path, part in walk(statements) if part[0] in CONFIGURING]
    for path in sorted(paths, reverse=True):
        if rng.random() < 0.75:
            shorter = replace(statements, path, [])
            if is_valid(shorter, configuration):
                statements = shorter
    for path, statement in list(walk(statements)):
        changed = with_old_operand(rng, statement)
        if changed != statement and rng.random() < 0.4:
            other = replace(statements, path, [changed])
            if is_valid(other, configuration):
                statements = other
    return statements


def valid_kernel(seed, configuration):
    """Return the statements of a kernel that breaks no rule."""
    rng = random.Random(f"{seed} {configuration}")
    while True:
        statements = [("startup", *rng.sample(INPUTS, 2), rng.choice(OUTPUTS))]
        for _ in range(rng.randint(1, 4)):
            part = phase(rng, configuration)
            if rng.random() < 0.25:
                part = [("if", rng.choice(ARGUMENTS), part, [])]
            statements += part
        if is_valid(statements, configuration):
            return simplify(rng, statements, configuration)


def mutate(rng, statements):
    """Return (kind of change, kernel) with one random change."""
    calls = [(p, s) for p, s in walk(statements) if s[0] not in BLOCKS]
    path, statement = rng.choice(calls)
    change = rng.choice(("delete", "operand", "operand", "move", "guard", "duplicate"))
    if change == "delete":
        return change, replace(statements, path, [])
    if change == "duplicate":
        return change, replace(statements, path, [statement, statement])
    if change == "guard" and inside_function(statements, path):
        change = "operand"
    if change == "guard":
        guarded = ("if", rng.choice(ARGUMENTS), [statement], [])
        return change, replace(statements, path, [guarded])
    if change == "move":
        target, other = rng.choice(calls)
        if target[: len(path)] == path:
            return change, statements
        if target > path:
            moved = replace(statements, target, [other, statement])
            return change, replace(moved, path, [])
        return change, replace(
            replace(statements, path, []), target, [statement, other]
        )
    return change, replace(statements, path, [other_operand(rng, statement)])


def inside_function(statements, path):
    """Whether a statement is in a function without access to runtime arguments."""
    return any(
        outer[0] == "outline" and path[: len(place)] == place
        for place, outer in walk(statements)
    )


def other_operand(rng, statement):
    """Return the call with one operand or the operation replaced."""
    kind, *values = statement
    if kind in ("init", "run") and rng.random() < 0.5:
        values[0] = rng.choice(sorted(oracle.OPERATIONS))
    elif kind == "run":
        index = rng.randrange(1, 6)
        choices = INPUTS if index < 3 else range(12)
        values[index] = rng.choice(choices)
    elif kind in ("init", "startup"):
        values[rng.randrange(1 if kind == "init" else 0, 2)] = rng.choice(INPUTS)
    elif kind in FORMATTING:
        values[rng.randrange(len(values))] = rng.choice(INPUTS)
    elif kind in PACK_FORMATTING:
        values[rng.randrange(len(values))] = rng.choice(OUTPUTS)
    elif kind == "pack":
        index = rng.randrange(2)
        values[index] = rng.choice(OUTPUTS if index else range(12))
    elif len(values) == 2:
        values[1] = rng.choice((1, 2, 3, 4))
    return (kind, *values)


def broken_kernel(seed, configuration):
    """Return (kind of change, statements) for a kernel that breaks a rule.

    The rule is chosen by the seed. A change that breaks only this rule of the property
    is preferred to one that breaks others, too, and that to one that breaks only other
    rules.
    """
    statements = valid_kernel(seed, configuration)
    rng = random.Random(f"broken {seed} {configuration}")
    role, name, rule = TARGETS[seed % len(TARGETS)]
    partly = fallback = None
    for _ in range(MUTATIONS_PER_KERNEL):
        change, mutant = mutate(rng, statements)
        broken = oracle.judge(mutant, configuration).broken
        if broken:
            fallback = fallback or (change, mutant)
        hits = [(rule or "") in entry[1] for entry in broken.get((role, name), ())]
        if hits and all(hits):
            return change, mutant
        if any(hits):
            partly = partly or (change, mutant)
    return partly or fallback
