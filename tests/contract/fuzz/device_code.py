"""Compile a kernel with SFPI GCC and run it to get the Tensix instructions it issues.

`run_kernel` interprets the RISC-V code of one role and expands MOP and REPLAY as the
ISA documentation describes. Circular buffers always have tiles and free space,
semaphores read as zero, and every runtime argument is taken from `arguments`. The
result does not depend on any table or analysis of tt-contract-check.

The interpreter knows the firmware symbols in FIRMWARE. Others have the address zero.
"""

import re
import shutil
import struct
import subprocess
import sys
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import backends  # noqa: E402
import run_cases  # noqa: E402

NO_MACROS = "-DDISABLE_SFPLOADMACRO"
LOG_MARKER = re.compile(r"\s*(\x1b\[\d+m)?\(build\.cpp:\d+\)(\x1b\[\d+m)?\s*$")
ARRAY = re.compile(r"(?P<name>\w+)\[\d+\] = \{(?P<values>[^}]*)\}")
MASK = 0xFFFFFFFF
MAX_STEPS = 3_000_000

ADDRESS_MODES = {
    "wh": {
        register: mode
        for mode in range(8)
        for register in (7 + 2 * mode, 23 + mode, 48 + mode)
    },
    "bh": {
        register: mode
        for mode in range(8)
        for register in (12 + mode, 28 + mode, 47 + mode)
    },
}
ADDRESS_MODE_BANK = 2

CB_ENTRY = 32
CB_COUNT = 64
ARGUMENTS = 0x00300000
CB_INTERFACE = 0x00200000
FIRMWARE = {
    "__instrn_buffer": 0xFFE40000,
    "__global_pointer$": 0x00100800,
    "cb_interface": CB_INTERFACE,
    "rta_l1_base": 0x00201000,
    "crta_l1_base": 0x00201004,
    "_ZN7ckernel12cfg_state_idE": 0x00201008,
    "_ZN7ckernel14dest_offset_idE": 0x0020100C,
}
STACK = 0x00400000
MOP_CONFIG = 0xFFB80000
STREAMS = range(0xFFB40000, 0xFFB80000)
STREAM_OFFSETS = range(0x40000, 0x80000)
REGISTER_FILE = range(0xFFE00000, 0xFFE40000)
INSTRUCTION_BUFFER = range(0xFFE40000, 0xFFE80000)
SEMAPHORES = range(0xFFE80000, 0xFFEC0000)
CONFIGURATION = range(0xFFEF0000, 0xFFF00000)
TILES_AVAILABLE = 0x4000

OP_MOP, OP_NOP, OP_MOP_CFG, OP_REPLAY = 0x01, 0x02, 0x03, 0x04
OP_SETDMAREG, OP_SETADCXX, OP_WRCFG, OP_SETC16 = 0x45, 0x5E, 0xB0, 0xB2
OP_RMWCIB = range(0xB3, 0xB7)
OP_REG2FLOP, OP_STOREREG = 0x48, 0x67
THCON_CONFIGURATION = {"wh": 52, "bh": 64}
OP_LOAD, OP_LOADI, OP_STORE, OP_MOV = 0x70, 0x71, 0x72, 0x7C
OP_CONFIG, OP_SWAP, OP_LOADMACRO = 0x91, 0x92, 0x93
WITHOUT_RESULT = {OP_STORE, 0x7B, 0x87, 0x88, 0x8A, 0x8B, 0x8C, 0x8F}
THREE_OPERANDS = {0x84, 0x85, 0x86, 0x98}
OP_LUT, OP_LUTFP32, OP_TRANSPOSE = 0x73, 0x95, 0x8C
OP_NOP, OP_SHIFT_WORDS, SHIFT_BY_IMMEDIATE = 0x8F, 0x94, 6
IMMEDIATE_ARITHMETIC = {0x74, 0x75}
TARGET_IS_SOURCE = {0x7E, 0x7F, 0x8D}
TARGET_IS_SOURCE_WITHOUT_IMMEDIATE = {0x79, 0x7A, 0x82, 0x83, 0x89}
DATA_REGISTERS = 8
SFPU_OPERATIONS = range(0x70, 0x9A)
EXECUTING = {
    *range(0x08, 0x0C),
    *range(0x12, 0x14),
    *range(0x16, 0x19),
    *range(0x26, 0x29),
    0x30,
    *range(0x33, 0x35),
    *range(0x41, 0x44),
    *(set(SFPU_OPERATIONS) - {OP_LOADI, OP_CONFIG, 0x8F}),
}
FIRST_CONSTANT, FIRST_TEMPLATE_WRITE = 11, 12


class CompileError(Exception):
    """SFPI GCC rejects the kernel. The text holds its messages."""


def buffer_of_stream(address):
    """Return the buffer whose counters are in a stream register."""
    return address >> 12 & 0x3F


class ExecutionError(Exception):
    """The kernel does not end, or uses something that the interpreter does not have."""


@dataclass
class Trace:
    """What one role did.

    `events` holds, in order, ("mark", n, state) for `mark(n)`, ("insn", word, inputs)
    for each expanded Tensix instruction, and ("write", address, value) for each write
    of a configuration or general purpose register by RISC-V code. `state` is a snapshot
    of the configuration that Tensix instructions and RISC-V code have written. `inputs`
    are the values of the SFPU constants, macro registers and address modes that an SFPU
    instruction uses. `sfpu_writes` and `replay_writes` map the number of the latest
    mark to the registers and slots that were written after it, `sfpu_reads` and
    `replay_reads` to the ones that were read before they were written.
    `data_writes` and `data_reads` do the same for the SFPU data registers. `executed`
    holds (word, inputs, digest) for each instruction that unpacks, computes or packs,
    without the SFPU instructions that load constants, because an init has them, too.
    The digest stands for the configuration at that point. `waited` and `released` hold
    the buffers whose tile counters were read and changed.
    """

    events: list = field(default_factory=list)
    replay_writes: dict = field(default_factory=dict)
    replay_reads: dict = field(default_factory=dict)
    sfpu_writes: dict = field(default_factory=dict)
    sfpu_reads: dict = field(default_factory=dict)
    data_writes: dict = field(default_factory=dict)
    data_reads: dict = field(default_factory=dict)
    executed: list = field(default_factory=list)
    waited: set = field(default_factory=set)
    released: set = field(default_factory=set)

    def segments(self, first, last):
        """Yield (state, events) for each time that execution goes from one mark to the
        other."""
        state, events = None, []
        for event in self.events:
            if event[:2] == ("mark", first):
                state, events = event[2], []
            elif event[:2] == ("mark", last) and state is not None:
                yield state, events
                state = None
            elif state is not None:
                events.append(event)


def mark(number):
    """Return a C++ statement that names a position in the trace. 0 < number < 2048."""
    return f'asm volatile("addi zero, zero, {number}");'


def without_marks(text):
    """Remove the statements of `mark`. The checker cannot know their effect."""
    return re.sub(r'asm volatile\("addi zero, zero, \d+"\);', "", text)


def set_formats(descriptors, formats):
    """Give buffers a format. `formats` maps a buffer to (format, tile size).

    A third number is the format in the registers, if it is another one than in memory.
    """
    for match in reversed(list(ARRAY.finditer(descriptors))):
        unit, field_ = match["name"].split("_", 1)
        if field_ not in ("src_format", "dst_format", "tile_size"):
            continue
        is_in_memory = field_ == ("dst_format" if unit == "pack" else "src_format")
        values = match["values"].split(",")
        for buffer, (data_format, size, *loaded) in formats.items():
            number = data_format if is_in_memory or not loaded else loaded[0]
            values[buffer] = str(size if field_ == "tile_size" else number)
        descriptors = (
            descriptors[: match.start("values")]
            + ",".join(value.strip() for value in values)
            + descriptors[match.end("values") :]
        )
    return descriptors


def write_context(arch, directory, text, metal, sfpi, macros, formats=None, wide=False):
    """Write the capture of one kernel and return its log. `macros` allows SFPLOADMACRO.

    `formats` is described at `set_formats`. The default is the one of the fixture.
    `wide` selects 32-bit datums in the destination register.
    The fixtures were captured on hardware. The definition that disables SFPLOADMACRO is
    therefore added if `macros` is false.
    """
    log = run_cases.write_capture(arch, directory, text, metal, sfpi)
    lines = log.read_text().replace(f"{NO_MACROS} ", "")
    if not macros:
        lines = lines.replace(" -DUCK_CHLKC_", f" {NO_MACROS} -DUCK_CHLKC_")
    log.write_text(lines)
    for path in directory.rglob("chlkc_descriptors.h"):
        descriptors = set_formats(path.read_text(), formats or {})
        if wide:
            narrow = "DST_ACCUM_MODE = false"
            if descriptors.count(narrow) != 1:
                raise ValueError(f"{narrow!r} does not occur exactly once")
            descriptors = descriptors.replace(narrow, "DST_ACCUM_MODE = true")
        path.write_text(descriptors)
    return log


def compile_role(log, role, sfpi, explicit_replay=False):
    """Compile and link one role of a captured kernel. Returns the ELF file.

    Like the JIT build, it uses link-time optimization with -O3. The firmware symbols
    have made-up addresses. With `explicit_replay`, the compiler does not record loops
    in replay slots by itself.
    """
    trisc = f"-DCOMPILE_FOR_TRISC={backends.ROLES.index(role)}"
    line = next(line for line in log.read_text().splitlines() if trisc in line)
    command = LOG_MARKER.sub("", line.split("g++ compile cmd: ")[1]).split()
    if explicit_replay:
        command.append("-mno-tt-tensix-optimize-replay")
    target = log.parent / command[command.index("-o") + 1]
    child = subprocess.run(command, cwd=target.parent, capture_output=True, text=True)
    if child.returncode != 0:
        raise CompileError(child.stderr)
    options = [part for part in command if part.startswith(("-f", "-m", "-O"))]
    return link(target, Path(sfpi) / "compiler/bin", options)


def link(target, tools, options):
    linked = target.with_suffix(".elf")
    command = [
        tools / "riscv-tt-elf-g++",
        *options,
        "-nostartfiles",
        "-Wl,--no-relax,-Ttext=0x10000,-Tdata=0x100000,--entry=_Z11kernel_mainv",
        "-Wl,--noinhibit-exec,--unresolved-symbols=ignore-all",
        *(f"-Wl,--defsym={name}={value}" for name, value in FIRMWARE.items()),
        "-o",
        linked,
        target,
    ]
    child = subprocess.run(command, capture_output=True, text=True)
    if child.returncode != 0:
        raise CompileError(child.stderr)
    return linked


def signed(value, bits=32):
    value &= (1 << bits) - 1
    return value - (1 << bits) if value >> (bits - 1) else value


def load_elf(path):
    data = Path(path).read_bytes()
    entry, header = struct.unpack_from("<II", data, 24)
    memory = {}
    size, count = struct.unpack_from("<HH", data, 42)
    for index in range(count):
        kind, offset, address, _, length = struct.unpack_from(
            "<IIIII", data, header + index * size
        )
        if kind == 1:
            for position in range(length):
                memory[address + position] = data[offset + position]
    return entry, memory


class Tensix:
    """The MOP and replay expanders and the shared SFPU registers of one thread."""

    def __init__(self, arch, trace):
        self.trace = trace
        self.count_mask = 0x3FF if arch == "bh" else 0x7F
        self.address_modes = ADDRESS_MODES[arch]
        self.thcon = THCON_CONFIGURATION[arch]
        self.digest = None
        self.mop = [0] * 9
        self.mask_high = 0
        self.slots = {}
        self.recording = None
        self.registers = {}
        self.locals = {}
        self.mark = 0
        self.state = {}
        self.half_registers = {}
        self.tile_counters = {}

    def pass_mark(self, number):
        self.mark = number
        self.trace.events.append(("mark", number, dict(self.state)))

    def release(self, buffer, register):
        total = self.half_registers.get(2 * register, 0)
        if total != self.tile_counters.get(buffer, 0):
            self.trace.released.add(buffer)
        self.tile_counters[buffer] = total

    def issue(self, word):
        operation = word >> 24
        if operation == OP_STOREREG and (word << 2) & 0xFFFFF in STREAM_OFFSETS:
            self.release(buffer_of_stream(word << 2), word >> 18 & 0x3F)
        if operation == OP_MOP_CFG:
            self.mask_high = word & 0xFFFF
        elif operation == OP_MOP:
            for part in self.expand(word):
                self.replay(part)
        else:
            self.replay(word)

    def expand(self, word):
        config = self.mop
        if not word >> 23 & 1:
            yield from self.expand_masked(word, config)
            return
        outer, inner = config[0] & self.count_mask, config[1] & self.count_mask
        start, end0, end1, first, second, last, last_inner = config[2:9]
        flip = 0
        if not is_nop(second):
            flip = first ^ second
            inner *= 2
        for round_ in range(outer):
            if not is_nop(start):
                yield start
            for step in range(inner):
                if step != inner - 1:
                    yield first
                else:
                    yield last if round_ == outer - 1 else last_inner
                first ^= flip
            if not is_nop(end0):
                yield end0
                if not is_nop(end1):
                    yield end1

    def expand_masked(self, word, config):
        mask = self.mask_high << 16 | word & 0xFFFF
        flags, second, *rest = config[1:9]
        for _ in range((word >> 16 & 0x7F) + 1):
            if mask & 1:
                yield rest[4]
                if flags & 1:
                    yield config[8]
            else:
                yield from rest[:4] if flags & 2 else rest[:1]
                if flags & 1:
                    yield second
            mask >>= 1

    def replay(self, word):
        if self.recording:
            slot, count, execute = self.recording
            self.slots[slot % 32] = word
            self.trace.replay_writes.setdefault(self.mark, {})[slot % 32] = word
            self.recording = (slot + 1, count - 1, execute) if count > 1 else None
            if execute:
                self.execute(word)
            return
        if word >> 24 != OP_REPLAY:
            self.execute(word)
            return
        slot, count = word >> 14 & 0x1F, word >> 4 & 0x3F
        if word & 1:
            self.recording = slot, count, word >> 1 & 1
            return
        for index in range(slot, slot + count):
            word = self.slots.get(index % 32, "unset")
            if index % 32 not in self.trace.replay_writes.get(self.mark, {}):
                reads = self.trace.replay_reads.setdefault(self.mark, {})
                reads.setdefault(index % 32, word)
            self.execute(word)

    def execute(self, word):
        if word == "unset":
            self.trace.events.append(("insn", word, ()))
            return
        operation = word >> 24
        inputs = self.inputs(word) if operation in SFPU_OPERATIONS else ()
        if operation in SFPU_OPERATIONS:
            written = self.trace.data_writes.setdefault(self.mark, set())
            reads = self.trace.data_reads.setdefault(self.mark, set())
            reads |= data_sources(word) - written
            written |= data_targets(word)
        for name, value in inputs:
            if name not in self.trace.sfpu_writes.get(self.mark, {}):
                self.trace.sfpu_reads.setdefault(self.mark, {})[name] = value
        self.trace.events.append(("insn", word, inputs))
        if operation in EXECUTING:
            if self.digest is None:
                self.digest = hash(frozenset(self.state.items()))
            self.trace.executed.append((word, inputs, self.digest))
        else:
            self.digest = None
        if operation in SFPU_OPERATIONS:
            self.update(word)
        else:
            self.track(word)

    def track(self, word):
        operation = word >> 24
        if operation == OP_SETC16:
            register = word >> 16 & 0xFF
            self.state["thread", register] = word & 0xFFFF
            if register in self.address_modes:
                mode = self.address_modes[register]
                parts = (r for r, m in self.address_modes.items() if m == mode)
                values = (self.state.get(("thread", part), 0) for part in parts)
                self.write(f"address{mode}", ":".join(map(str, values)))
        elif operation == OP_SETADCXX:
            for unit in range(3):
                if word >> 21 + unit & 1:
                    self.state["counter", unit] = word & 0x1FFFFF
        elif operation == OP_SETDMAREG and not word >> 7 & 1:
            self.half_registers[word & 0x7F] = word >> 8 & 0xFFFF
        elif operation == OP_WRCFG:
            count = 4 if word >> 15 & 1 else 1
            self.copy_registers(word >> 16 & 0xFF, word & 0x7FF, count)
        elif operation == OP_REG2FLOP and not word >> 21 & 1:
            source, target = word & 0x3F, word >> 6 & 0x7F
            if word >> 22 & 3:
                self.copy_registers(source, self.thcon + target, 1)
            else:
                self.copy_registers(source & ~3, self.thcon + (target & ~3), 4)
        elif operation in OP_RMWCIB:
            shift = 8 * (operation - OP_RMWCIB.start)
            mask, value = (word >> 16 & 0xFF) << shift, (word >> 8 & 0xFF) << shift
            key = "config", word & 0xFF
            self.state[key] = self.state.get(key, 0) & ~mask | value & mask

    def copy_registers(self, source, target, count):
        """Copy general purpose registers to configuration words."""
        for index in range(count):
            low, high = (
                self.half_registers.get(2 * (source + index) + half, 0)
                for half in (0, 1)
            )
            self.state["config", target + index] = high << 16 | low

    def write_register(self, address, value):
        if address in REGISTER_FILE:
            index = (address - REGISTER_FILE.start) // 4 * 2
            self.half_registers[index] = value & 0xFFFF
            self.half_registers[index + 1] = value >> 16
        else:
            self.state["config", (address - CONFIGURATION.start) // 4] = value
            self.digest = None

    def inputs(self, word):
        operation = word >> 24
        if operation == OP_LOADMACRO:
            return self.macro_inputs(word >> 22 & 3) + self.address_input(word)
        if operation in (OP_LOAD, OP_STORE):
            return self.address_input(word)
        if operation in (OP_LOADI, 0x73, 0x74, 0x75, OP_CONFIG):
            return ()
        fields = [word >> 8 & 15]
        if operation in THREE_OPERANDS or operation == 0x8E:
            fields.append(word >> 12 & 15)
        if operation in THREE_OPERANDS:
            fields.append(word >> 16 & 15)
        return tuple(
            (f"L{index}", self.registers.get(f"L{index}", "startup"))
            for index in sorted(set(fields))
            if FIRST_CONSTANT <= index < 15
        )

    def address_input(self, word):
        if self.count_mask == 0x7F:
            bank = self.state.get(("thread", ADDRESS_MODE_BANK), 0)
            mode = (word >> 14 & 3) + 4 * bank
        else:
            mode = word >> 13 & 7
        name = f"address{mode}"
        return ((name, self.registers.get(name, "startup")),)

    def macro_inputs(self, macro):
        sequence = self.registers.get(f"sequence{macro}", "startup")
        used = [f"sequence{macro}", "misc"]
        if isinstance(sequence, int):
            chosen = {sequence >> shift & 7 for shift in (0, 8, 16, 24)}
            used += [f"template{index - 4}" for index in sorted(chosen) if index > 3]
        return tuple((name, self.registers.get(name, "startup")) for name in used)

    def update(self, word):
        operation = word >> 24
        if operation == OP_LOADI:
            self.load_immediate(word)
        elif operation == OP_CONFIG:
            self.configure(word)
        elif operation in (OP_LOAD, 0x73, OP_LOADMACRO):
            self.locals.pop(word >> 20 & 7, None)
        elif operation == OP_SWAP:
            self.locals.pop(word >> 4 & 15, None)
            self.locals.pop(word >> 8 & 15, None)
        elif operation not in WITHOUT_RESULT:
            self.compute(word)

    def compute(self, word):
        target = word >> 4 & 15
        if target >= FIRST_TEMPLATE_WRITE:
            self.write(f"template{target - FIRST_TEMPLATE_WRITE}", word)
            return
        copied = word >> 24 == OP_MOV and word & 15 in (0, 2)
        value = self.locals.get(word >> 8 & 15) if copied else None
        self.locals[target] = value

    def load_immediate(self, word):
        target, mode, value = word >> 20 & 15, word >> 16 & 15, word & 0xFFFF
        known = self.locals.get(target) or 0
        self.locals[target] = {
            0: value << 16,
            1: (value & 0x8000) << 16
            | ((value >> 10 & 0x1F) + 112) << 23
            | (value & 0x3FF) << 13,
            2: value,
            4: signed(value, 16) & MASK,
            8: value << 16 | known & 0xFFFF,
            10: known & 0xFFFF0000 | value,
        }.get(mode)

    def configure(self, word):
        target, mode, immediate = word >> 4 & 15, word & 15, word >> 8 & 0xFFFF
        name = (
            [f"template{i}" for i in range(4)]
            + [f"sequence{i}" for i in range(4)]
            + ["misc", "unused9", "unused10", "L11", "L12", "L13", "L14", "lanes"]
        )[target]
        value = immediate if mode & 1 else self.locals.get(0)
        value = "?" if value is None else value
        if name.startswith("L1") and mode & 1:
            value = "default"
        if target in (8, 15) and mode & 6:
            value = f"{self.registers.get(name)} {mode & 6} {value}"
        self.write(name, value)

    def write(self, name, value):
        self.registers[name] = value
        self.trace.sfpu_writes.setdefault(self.mark, {})[name] = value


def data_sources(word):
    """Return the numbers of the SFPU data registers that an instruction reads."""
    operation, target = word >> 24, word >> 4 & 15
    if operation == OP_STORE:
        used = [word >> 20 & 15]
    elif operation in (OP_LOAD, OP_LOADI, OP_LOADMACRO, OP_NOP):
        used = []
    elif operation == OP_SHIFT_WORDS and word & 15 == SHIFT_BY_IMMEDIATE:
        used = [word >> 12 & 15]
    elif operation == OP_LUT:
        used = range(4)
    elif operation == OP_LUTFP32:
        used = range(7)
    elif operation == OP_TRANSPOSE:
        used = range(DATA_REGISTERS)
    elif operation in IMMEDIATE_ARITHMETIC:
        used = [target]
    elif operation == OP_CONFIG:
        used = [] if word & 1 else [0]
    else:
        used = [word >> 8 & 15]
        if operation in THREE_OPERANDS or operation == 0x8E:
            used.append(word >> 12 & 15)
        if operation in THREE_OPERANDS:
            used.append(word >> 16 & 15)
        if operation in (OP_SWAP, *TARGET_IS_SOURCE):
            used.append(target)
        if operation in TARGET_IS_SOURCE_WITHOUT_IMMEDIATE and not word & 1:
            used.append(target)
    return {register for register in used if register < DATA_REGISTERS}


def data_targets(word):
    """Return the numbers of the SFPU data registers that an instruction writes.

    An SFPLOADMACRO counts as a write of all, because its templates are not decoded.
    """
    operation = word >> 24
    if operation in (OP_LOAD, OP_LOADI, OP_LUT):
        used = [word >> 20 & 7]
    elif operation in (OP_TRANSPOSE, OP_LOADMACRO):
        used = range(DATA_REGISTERS)
    elif operation == OP_SWAP:
        used = [word >> 4 & 15, word >> 8 & 15]
    elif operation in WITHOUT_RESULT or operation == OP_CONFIG:
        used = []
    else:
        used = [word >> 4 & 15]
    return {register for register in used if register < DATA_REGISTERS}


def is_nop(word):
    return word >> 24 == OP_NOP


class Processor:
    """A RISC-V core with the parts of RV32IM, Zba, Zbb, Zaamo that SFPI GCC emits."""

    def __init__(self, arch, elf, arguments):
        self.pc, self.memory = load_elf(elf)
        self.trace = Trace()
        self.tensix = Tensix(arch, self.trace)
        self.registers = [0] * 32
        self.registers[1], self.registers[2] = 0xDEAD0000, STACK
        self.registers[3] = FIRMWARE["__global_pointer$"]
        self.words = {}
        for index in range(CB_COUNT):
            base = CB_INTERFACE + index * CB_ENTRY
            start = 0x01000000 + index * 0x100000
            entry = (0x80000, start + 0x80000, 0x80, 0x1000, start, start, 0, 0)
            for offset, value in enumerate(entry):
                self.store(base + 4 * offset, value, 4)
        for name in ("rta_l1_base", "crta_l1_base"):
            self.store(FIRMWARE[name], ARGUMENTS, 4)
        for index, value in enumerate(arguments):
            self.store(ARGUMENTS + 4 * index, value, 4)

    def load(self, address, size):
        if address in STREAMS:
            self.trace.waited.add(buffer_of_stream(address))
            return TILES_AVAILABLE if self.receives(address) else 0
        if address in SEMAPHORES:
            return 0
        return sum(
            self.memory.get(address + index, 0) << 8 * index for index in range(size)
        )

    def receives(self, address):
        return self.trace_role == "unpack"

    def store(self, address, value, size):
        value &= (1 << 8 * size) - 1
        if address in INSTRUCTION_BUFFER:
            self.tensix.issue(value)
            return
        if MOP_CONFIG <= address < MOP_CONFIG + 36:
            self.tensix.mop[(address - MOP_CONFIG) // 4] = value
            return
        if address in CONFIGURATION or address in REGISTER_FILE:
            self.trace.events.append(("write", address, value))
            self.tensix.write_register(address, value)
        for index in range(size):
            self.memory[address + index] = value >> 8 * index & 0xFF

    def run(self, role):
        self.trace_role = role
        for _ in range(MAX_STEPS):
            if self.pc == 0xDEAD0000:
                return self.trace
            word = self.words.get(self.pc)
            if word is None:
                word = self.words[self.pc] = self.load(self.pc, 4)
            if word & 3 != 3:
                self.tensix.issue(word >> 2 | (word & 3) << 30)
                self.pc += 4
            else:
                self.step(word)
        raise ExecutionError(f"no end after {MAX_STEPS} instructions")

    def step(self, word):
        operation, target = word & 0x7F, word >> 7 & 31
        function, first, second = word >> 12 & 7, word >> 15 & 31, word >> 20 & 31
        a, b = self.registers[first], self.registers[second]
        following, result = self.pc + 4, None
        if operation == 0x37:
            result = word & 0xFFFFF000
        elif operation == 0x17:
            result = self.pc + (word & 0xFFFFF000)
        elif operation == 0x6F:
            result = following
            offset = (word >> 31 << 20) | (word >> 12 & 0xFF) << 12
            offset |= (word >> 20 & 1) << 11 | (word >> 21 & 0x3FF) << 1
            following = self.pc + signed(offset, 21)
        elif operation == 0x67:
            result = following
            following = a + signed(word >> 20, 12) & MASK & ~1
        elif operation == 0x63:
            offset = (word >> 31 << 12) | (word >> 7 & 1) << 11
            offset |= (word >> 25 & 0x3F) << 5 | (word >> 8 & 15) << 1
            if taken(function, a, b):
                following = self.pc + signed(offset, 13)
        elif operation == 0x03:
            size = 1 << (function & 3)
            result = self.load(a + signed(word >> 20, 12) & MASK, size)
            if function < 2:
                result = signed(result, 8 * size)
        elif operation == 0x23:
            offset = signed(word >> 25 << 5 | word >> 7 & 31, 12)
            self.store(a + offset & MASK, b, 1 << function)
        elif operation == 0x13:
            if word == word & 0xFFF00000 | 0x13 and word >> 20:
                self.tensix.pass_mark(word >> 20)
            result = immediate_result(function, a, word >> 20)
        elif operation == 0x33:
            result = register_result(function, word >> 25, a, b, second)
        elif operation not in (0x0F, 0x73):
            raise ExecutionError(f"instruction {word:#010x} at {self.pc:#x}")
        if result is not None and target:
            self.registers[target] = result & MASK
        self.pc = following & MASK


def taken(function, a, b):
    if function in (4, 5):
        a, b = signed(a), signed(b)
    if function in (0, 1):
        return (a == b) != bool(function)
    return (a < b) != bool(function & 1)


def immediate_result(function, a, field_):
    value, amount = signed(field_, 12), field_ & 31
    if function == 0:
        return a + value
    if function == 2:
        return int(signed(a) < value)
    if function == 3:
        return int(a < value & MASK)
    if function == 4:
        return a ^ value
    if function == 6:
        return a | value
    if function == 7:
        return a & value
    kind = field_ >> 5
    if function == 1:
        unary = {0: count_zeros(a), 1: trailing_zeros(a), 2: a.bit_count()}
        unary |= {4: signed(a, 8), 5: signed(a, 16)}
        choices = {0x00: a << amount, 0x14: a | 1 << amount, 0x24: a & ~(1 << amount)}
        choices |= {0x34: a ^ 1 << amount}
        found = unary.get(amount) if kind == 0x30 else choices.get(kind)
    else:
        choices = {0x00: a >> amount, 0x20: signed(a) >> amount}
        choices |= {0x24: a >> amount & 1, 0x30: a >> amount | a << (32 - amount)}
        if field_ == 0x698:
            choices[kind] = int.from_bytes(a.to_bytes(4, "little"), "big")
        found = choices.get(kind)
    if found is None:
        raise ExecutionError(f"immediate operation {function} {field_:#x}")
    return found


def register_result(function, kind, a, b, second):
    if kind == 1:
        return multiply(function, a, b)
    amount = b & 31
    choices = {
        (0, 0x00): lambda: a + b,
        (0, 0x20): lambda: a - b,
        (1, 0x00): lambda: a << amount,
        (2, 0x00): lambda: int(signed(a) < signed(b)),
        (3, 0x00): lambda: int(a < b),
        (4, 0x00): lambda: a ^ b,
        (5, 0x00): lambda: a >> amount,
        (5, 0x20): lambda: signed(a) >> amount,
        (6, 0x00): lambda: a | b,
        (7, 0x00): lambda: a & b,
        (2, 0x10): lambda: (a << 1) + b,
        (4, 0x10): lambda: (a << 2) + b,
        (6, 0x10): lambda: (a << 3) + b,
        (4, 0x20): lambda: a ^ ~b,
        (6, 0x20): lambda: a | ~b,
        (7, 0x20): lambda: a & ~b,
        (4, 0x05): lambda: min(signed(a), signed(b)),
        (5, 0x05): lambda: min(a, b),
        (6, 0x05): lambda: max(signed(a), signed(b)),
        (7, 0x05): lambda: max(a, b),
        (4, 0x04): lambda: a & 0xFFFF,
        (1, 0x30): lambda: a << amount | a >> (32 - amount),
        (5, 0x30): lambda: a >> amount | a << (32 - amount),
        (1, 0x24): lambda: a & ~(1 << amount),
        (5, 0x24): lambda: a >> amount & 1,
        (1, 0x14): lambda: a | 1 << amount,
        (1, 0x34): lambda: a ^ 1 << amount,
        (5, 0x07): lambda: 0 if b == 0 else a,
        (7, 0x07): lambda: 0 if b else a,
    }
    if (function, kind) not in choices or (kind == 0x04 and second):
        raise ExecutionError(f"register operation {function} {kind:#x}")
    return choices[function, kind]()


def multiply(function, a, b):
    if function == 0:
        return a * b
    if function in (1, 2, 3):
        left = signed(a) if function < 3 else a
        return left * (signed(b) if function == 1 else b) >> 32
    if function in (4, 6):
        a, b = signed(a), signed(b)
    if b == 0:
        return -1 if function < 6 else a
    quotient = abs(a) // abs(b) * (1 if (a < 0) == (b < 0) else -1)
    return quotient if function < 6 else a - quotient * b


def count_zeros(value):
    return 32 - value.bit_length()


def trailing_zeros(value):
    return (value & -value).bit_length() - 1 if value else 32


def run_role(arch, log, role, sfpi, arguments=(), explicit_replay=False):
    """Compile, link and interpret one role of a captured kernel. Returns its trace."""
    elf = compile_role(log, role, sfpi, explicit_replay)
    return Processor(arch, elf, arguments).run(role)


def run_kernel(arch, text, role, metal, sfpi, macros, work, formats=None, **options):
    """Write a kernel to a new directory in `work` and return the trace of one role.

    `options` are the ones of `run_role`.
    """
    directory = Path(tempfile.mkdtemp(dir=work))
    try:
        log = write_context(arch, directory, text, metal, sfpi, macros, formats)
        return run_role(arch, log, role, sfpi, **options)
    finally:
        shutil.rmtree(directory)
