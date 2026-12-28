"""Decide which rules a generated kernel breaks by running it on a state machine.

A kernel is a list of statements. A statement is a tuple that starts with its kind:

  ("loop", count, body)           count is a number or the name of an argument
  ("if", argument, then, else)    takes `then` if the argument is not zero
  ("outline", body)               a call of a function that is not inlined
  ("startup", a, b, out)          compute_kernel_hw_startup, a to SrcA and b to SrcB
  ("init", operation, a, b)       for an entry of OPERATIONS and its circular buffers
  ("run", operation, a, b, tile_a, tile_b, dst)
  ("sfpu_init", name)             for an entry of sfpu_effects.json
  ("sfpu", name)
  ("uninit",)                     reduce_uninit
  ("format", a, b)                reconfig_data_format for SrcA and SrcB
  ("format_from", old_a, a, old_b, b)
  ("format_a", a) ("format_b", b) reconfig_data_format_srca and _srcb
  ("pack_format", out)            pack_reconfig_data_format
  ("pack_format_from", old, out)
  ("pack_init", out)
  ("acquire",) ("commit",) ("wait",) ("release",)
  ("wait_front", buffer, n) ("pop_front", buffer, n)
  ("reserve_back", buffer, n) ("push_back", buffer, n)
  ("pack", dst, buffer)
  ("text", code)                  code without effect on the state

The rules follow the compute API and LLK sources of the pinned TT-Metal revision. The
classes of equal programs in OPERATIONS and the entries of sfpu_effects.json come from
the instructions that SFPI GCC generates. Nothing here comes from the contracts of
tt-contract-check.
"""

import collections
import itertools
import json
import re
from dataclasses import dataclass, field
from pathlib import Path

ROLES = ("unpack", "math", "pack")
ARGUMENT_VALUES = (0, 1, 2, 3)
DST_TILES = 8
ONE = 0x3F800000
EFFECTS = json.loads((Path(__file__).with_name("sfpu_effects.json")).read_text())
WHOLE_TILE_WRITERS = {"fill_tile", "rand_tile"}
MIXED = "whole and reduced"
DST_OPERANDS = re.compile(r"[(,]\s*(\d+)(?=[,)])")
FORMATS = {0: (5, 2048), 1: (5, 2048), 2: (6, 1088), 3: (6, 1088)}
FORMATS |= {16: (5, 2048), 17: (6, 1088)}


@dataclass(frozen=True)
class Operation:
    """An FPU operation: its calls, and the programs that it needs.

    `sources` names the operand (a or b) that goes to SrcA and SrcB, or "-". Operations
    with the same `unpack` or `math` program issue the same instructions with the same
    configuration. `math_like` is a program that differs only in accumulation or in the
    handling of zeros, so that the effect of a mix-up depends on the data. `slots` are
    the replay slots that the init loads, `mask` is the packer mask it sets. The init of
    copy sets the zero flag of the sources so that -0.0 survives. A reconfiguration and
    all other inits except the one of transpose set it back (cmath_common.h).
    """

    init: str
    run: str
    sources: str
    unpack: str
    math: str
    math_like: str = ""
    slots: range = range(0)
    mask: str = ""


def binary_operations():
    for name in ("add", "sub", "mul"):
        accumulates = "" if name == "mul" else "+dst"
        yield name, Operation(
            f"{name}_init({{a}}, {{b}})",
            f"{name}_tiles({{a}}, {{b}}, {{i}}, {{j}}, {{dst}})",
            "ab",
            "ab",
            name,
            name + "+dst",
        )
        for part in ("rows", "cols", "scalar"):
            yield f"{name}_{part}", Operation(
                f"{name}_bcast_{part}_init({{a}}, {{b}})",
                f"{name}_tiles_bcast_{part}({{a}}, {{b}}, {{i}}, {{j}}, {{dst}})",
                "ab",
                f"ab {part}",
                f"{name} {part}",
            )
        for source, sources in (("SRCA", "-a"), ("SRCB", "a-")):
            reuse = f"<EltwiseBinaryReuseDestType::DEST_TO_{source}>"
            yield f"{name}_reuse_{source.lower()}", Operation(
                f"{name}_reuse_dest_init{reuse}({{a}})",
                f"{name}_reuse_dest_tiles{reuse}({{a}}, {{i}}, {{dst}})",
                sources,
                "a" if source == "SRCB" else "b with dst",
                name + accumulates,
                name,
            )


def reduce_operations():
    for pool, dimension in itertools.product(("SUM", "MAX"), ("ROW", "COL", "SCALAR")):
        types = f"<PoolType::{pool}, ReduceDim::REDUCE_{dimension}>"
        swapped = dimension == "ROW" and pool == "SUM"
        program = "COL" if dimension == "COL" else f"{pool} {dimension}"
        yield f"{pool.lower()}_{dimension.lower()}", Operation(
            f"reduce_init{types}({{a}}, {{b}}, 16)",
            f"reduce_tile{types}({{a}}, {{b}}, {{i}}, {{j}}, {{dst}})",
            "ba" if swapped else "ab",
            f"reduce {program}",
            "reduce MAX" if pool == "MAX" else f"reduce {pool} {dimension}",
            "*" if pool == "MAX" else "reduce MAX",
            range(16, 24) if swapped else range(0),
            dimension,
        )


OPERATIONS = {
    **dict(binary_operations()),
    **dict(reduce_operations()),
    "copy": Operation(
        "copy_init({a})", "copy_tile({a}, {i}, {dst})", "a-", "a", "copy", "transpose"
    ),
    "transpose": Operation(
        "transpose_init({a})",
        "transpose_tile({a}, {i}, {dst})",
        "a-",
        "transpose",
        "transpose",
        "copy",
    ),
    "matmul": Operation(
        "matmul_init({a}, {b})",
        "matmul_tiles({a}, {b}, {i}, {j}, {dst})",
        "ba",
        "matmul",
        "matmul",
        slots=range(16, 32),
    ),
}


@dataclass
class Verdicts:
    """The labels of a kernel.

    `broken` maps (role, property) to the statements that break a rule, each with the
    rule and whether it is broken every time the statement runs. `unknown` has the same
    keys for cases that the sources do not decide. A statement is named by its path: the
    indices of the nested blocks.
    """

    broken: dict = field(default_factory=dict)
    unknown: dict = field(default_factory=dict)

    def label(self, role, name):
        """Return broken, unknown or holds."""
        if self.broken.get((role, name)):
            return "broken"
        return "unknown" if self.unknown.get((role, name)) else "holds"


class Machine:
    """The state of the three threads for one run of a kernel."""

    def __init__(self, configuration, arguments):
        self.effects = EFFECTS[configuration]
        self.arguments = arguments
        self.formats = {"unpack": {}, "math": {}}
        self.pack_format = self.pack_layout = None
        self.unpack = self.math = self.math_owner = None
        self.mask = ""
        self.keeps_zeros = False
        self.registers = {}
        self.initialized = set()
        self.function = ()
        self.recorders = {}
        self.startup = "missing"
        self.math_owns = self.pack_owns = False
        self.waited = collections.Counter()
        self.reserved = collections.Counter()
        self.packed = collections.Counter()
        self.reduced = {}
        self.reopened = {"math": set(), "pack": set()}
        self.math_section = 0
        self.pack_section = 0
        self.visits = collections.Counter()
        self.found = collections.Counter()
        self.path = ()

    def finish(self):
        """Report threads that end different numbers of sections of Dst."""
        if self.math_section == self.pack_section:
            return
        role = "math" if self.math_section < self.pack_section else "pack"
        for self.path in self.reopened[role]:
            self.report(role, "windows", "section not closed")
        self.path = ()
        for role in ("math", "pack"):
            self.report(role, "windows", "different numbers of sections", False)
        self.doubt("pack", "configuration", "mask")

    def doubt(self, *rule):
        """Make a broken rule unknown, because the content of Dst is not settled."""
        for key in [key for key in self.found if key[1:] == (*rule, True)]:
            self.found[(*key[:-1], False)] += self.found.pop(key)

    def report(self, role, name, rule, certain=True):
        self.found[self.path, role, name, rule, certain] += 1

    def run(self, statements, prefix=()):
        for index, statement in enumerate(statements):
            path = prefix + (index,)
            kind = statement[0]
            if kind == "loop":
                count = statement[1]
                for _ in range(self.arguments.get(count, count)):
                    self.run(statement[2], path)
            elif kind == "if":
                taken = 0 if self.arguments[statement[1]] else 1
                self.run(statement[2 + taken], path + (taken,))
            elif kind == "outline":
                caller, self.function = self.function, path
                self.run(statement[1], path)
                self.function = caller
            elif kind != "text":
                self.path = path
                self.visits[path] += 1
                getattr(self, f"do_{kind}")(*statement[1:])

    def need_startup(self, role):
        if self.startup == "missing":
            self.report(role, "configuration", "startup", role != "math")
        elif self.startup == "late":
            for name in ("configuration", "windows", "shared-registers"):
                self.report(role, name, "late startup", False)

    def do_startup(self, a, b, out):
        first = sum(self.visits.values()) == 1
        self.startup = "done" if first else "late"
        for role in ("unpack", "math"):
            self.formats[role] = {"A": FORMATS[a], "B": FORMATS[b]}
        self.pack_format = self.pack_layout = FORMATS[out]
        self.mask = ""

    def set_format(self, source, buffer):
        """Apply a reconfiguration, which also restores the default zero flag."""
        for role in ("unpack", "math"):
            self.formats[role][source] = FORMATS[buffer]
        self.keeps_zeros = False

    def do_format(self, a, b):
        self.set_format("A", a)
        self.set_format("B", b)

    def do_format_a(self, a):
        self.set_format("A", a)

    def do_format_b(self, b):
        self.set_format("B", b)

    def do_format_from(self, old_a, a, old_b, b):
        for source, old, new in (("A", old_a, a), ("B", old_b, b)):
            if FORMATS[old] != FORMATS[new]:
                self.set_format(source, new)

    def do_pack_format(self, out):
        if self.mask:
            self.report("pack", "assertions", "reconfiguration under a mask")
        self.pack_format = self.pack_layout = FORMATS[out]

    def do_pack_format_from(self, old, out):
        if FORMATS[old] != FORMATS[out]:
            self.do_pack_format(out)

    def do_pack_init(self, out):
        """Apply the L1 offsets (Wormhole) or strides (Blackhole) of a format."""
        if self.mask:
            self.report("pack", "configuration", "init under a mask", False)
        self.pack_layout = FORMATS[out]

    def do_init(self, name, a, b):
        operation = OPERATIONS[name]
        self.unpack, self.math = operation.unpack, operation.math
        self.math_owner = name
        if name != "transpose":
            self.keeps_zeros = name == "copy"
        for slot in operation.slots:
            self.registers[f"slot{slot}"] = operation.math
            self.recorders[slot] = self.function
        if operation.mask:
            self.mask = operation.mask

    def do_uninit(self):
        self.mask = ""

    def do_run(self, name, a, b, tile_a, tile_b, dst):
        operation = OPERATIONS[name]
        buffers = {"a": a, "b": b}
        self.need_startup("unpack")
        self.need_startup("math")
        if self.unpack != operation.unpack:
            self.report("unpack", "configuration", "program")
        if self.math != operation.math:
            owner = OPERATIONS.get(self.math_owner)
            alike = owner and (
                operation.math_like in ("*", self.math)
                or owner.math_like in ("*", operation.math)
            )
            self.report("math", "configuration", "program", not alike)
        if name == "transpose" and self.keeps_zeros:
            self.report("math", "configuration", "zero flag", False)
        if name == "copy" and self.math == operation.math and not self.keeps_zeros:
            self.report("math", "configuration", "zero flag")
        for source, operand in zip("AB", operation.sources):
            if operand == "-":
                continue
            wanted = FORMATS[buffers[operand]]
            if self.formats["unpack"].get(source) != wanted:
                self.report("unpack", "configuration", "format")
            if self.formats["math"].get(source) != wanted:
                self.report("math", "configuration", "format", False)
        tiles = {"a": tile_a, "b": tile_b}
        for operand in set(operation.sources) - {"-"}:
            if tiles[operand] >= self.waited[buffers[operand]]:
                self.report("unpack", "windows", "tile not waited for")
        for slot in operation.slots:
            if self.registers.get(f"slot{slot}") != operation.math:
                reads = self.math == operation.math
                self.report("math", "shared-registers", "replay slot", reads)
                break
        self.use_dst(dst)
        is_mixed = "-" in operation.sources and self.reduced.get(
            (self.math_section, dst)
        )
        self.reduced[self.math_section, dst] = MIXED if is_mixed else operation.mask

    def use_dst(self, dst):
        if not self.math_owns:
            self.report("math", "windows", "dst not acquired")
        if dst >= DST_TILES:
            self.report("math", "windows", "dst index")

    def overwrite_recorded_slots(self, name):
        """Apply the slots that the compiler records by itself for an operation.

        It avoids the slots that the function of the operation records explicitly.
        """
        if "recorded" not in self.effects[name]:
            return
        first, last = map(int, self.effects[name]["recorded"].split("-"))
        for slot in range(first, last + 1):
            if self.recorders.get(slot, self.function) != self.function:
                self.registers[f"slot{slot}"] = "compiler"

    def do_sfpu_init(self, name):
        self.initialized.add(name)
        self.apply(name, "init")

    def apply(self, name, part):
        """Apply the writes of an init or of an operation.

        A value that depends on an argument is stored with the name of the operation.
        The content of a data register is stored with the name and the part.
        """
        for register, value in self.effects[name].get(part, {}).items():
            if value == "kept":
                value = name, part
            elif value == "?":
                value = name, value
            self.registers[register] = value

    def check_data_register(self, name, register):
        """Report a data register that no longer has what the init of `name` loaded.

        Another init could load the same values, so that case is not certain.
        """
        writer, part = self.registers.get(register, (None, "uses"))
        if writer != name:
            certain = part == "uses"
            self.report("math", "shared-registers", register, certain)

    def do_sfpu(self, name):
        different = False
        for register, wanted in self.effects[name].get("needs", {}).items():
            if wanted == "kept":
                self.check_data_register(name, register)
                continue
            actual = self.registers.get(register, "startup")
            if wanted == "?":
                wanted = name, "?"
            if actual != wanted:
                different = True
                arguments = isinstance(actual, tuple), isinstance(wanted, tuple)
                equal = all(arguments) or any(arguments) and ONE in (actual, wanted)
                self.report("math", "shared-registers", register, not equal)
        if name not in self.initialized and not different:
            for part in ("configuration", "shared-registers"):
                self.report("math", part, "init of an equal operation", False)
        self.apply(name, "uses")
        self.overwrite_recorded_slots(name)
        self.use_dst(0)
        operands = {
            self.reduced.get((self.math_section, int(dst)))
            for dst in DST_OPERANDS.findall(EFFECTS["calls"][name][2])
        }
        if name in WHOLE_TILE_WRITERS:
            self.reduced[self.math_section, 0] = ""
        elif any(operands) and len(operands - {None}) > 1:
            self.reduced[self.math_section, 0] = MIXED

    def do_acquire(self):
        if self.math_owns:
            self.report("math", "windows", "acquired twice", False)
            self.reopened["math"].add(self.path)
        self.math_owns = True

    def do_commit(self):
        if not self.math_owns:
            self.report("math", "windows", "commit without acquire", False)
        self.math_owns = False
        self.math_section += 1

    def do_wait(self):
        if self.pack_owns:
            self.report("pack", "windows", "waited twice", False)
            self.reopened["pack"].add(self.path)
        self.pack_owns = True

    def do_release(self):
        if not self.pack_owns:
            self.report("pack", "windows", "release without wait", False)
        self.pack_owns = False
        self.pack_section += 1

    def do_wait_front(self, buffer, count):
        self.waited[buffer] = max(self.waited[buffer], count)

    def do_pop_front(self, buffer, count):
        if count > self.waited[buffer]:
            self.report("unpack", "windows", "pop of a tile not waited for")
        self.waited[buffer] = max(0, self.waited[buffer] - count)

    def do_reserve_back(self, buffer, count):
        self.reserved[buffer] = max(self.reserved[buffer], count)

    def do_push_back(self, buffer, count):
        if count > self.reserved[buffer]:
            self.report("pack", "windows", "push of a tile not reserved")
        self.reserved[buffer] = max(0, self.reserved[buffer] - count)
        self.packed[buffer] = 0

    def do_pack(self, dst, buffer):
        self.need_startup("pack")
        if not self.pack_owns:
            self.report("pack", "windows", "dst not waited for")
        if dst >= DST_TILES:
            self.report("pack", "windows", "dst index")
        if self.packed[buffer] >= self.reserved[buffer]:
            self.report("pack", "windows", "tile not reserved")
        self.packed[buffer] += 1
        if self.pack_format != FORMATS[buffer]:
            self.report("pack", "configuration", "format")
        if self.pack_layout != FORMATS[buffer]:
            self.report("pack", "configuration", "layout")
        content = self.reduced.get((self.pack_section, dst))
        if self.mask != (content or ""):
            whole = content == "" and self.mask
            self.report("pack", "configuration", "mask", bool(whole))


def argument_names(statements):
    """Return the runtime arguments that a kernel uses."""
    names = set()
    for statement in statements:
        if statement[0] == "loop":
            names |= {statement[1]} if isinstance(statement[1], str) else set()
            names |= argument_names(statement[2])
        elif statement[0] == "outline":
            names |= argument_names(statement[1])
        elif statement[0] == "if":
            names |= {statement[1]}
            names |= argument_names(statement[2]) | argument_names(statement[3])
    return names


def judge(statements, configuration):
    """Execute a kernel for all arguments and return its Verdicts.

    `configuration` is a key of sfpu_effects.json, such as "wh-off".
    """
    names = sorted(argument_names(statements))
    visits, found = collections.Counter(), collections.Counter()
    for values in itertools.product(ARGUMENT_VALUES, repeat=len(names)):
        machine = Machine(configuration, dict(zip(names, values)))
        machine.run(statements)
        machine.finish()
        visits += machine.visits
        found += machine.found
    verdicts = Verdicts()
    for (path, role, name, rule, certain), count in found.items():
        part = verdicts.broken if certain else verdicts.unknown
        part.setdefault((role, name), {})[path, rule] = count >= visits[path]
    return verdicts
