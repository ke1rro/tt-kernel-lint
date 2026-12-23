"""Run SFPI-compiled TRISC code on the host and record what it asks the Tensix
coprocessor to do.

The RISC-V side is interpreted exactly (RV32IM, Zba, Zbb, Zaamo, Zicsr). The Tensix side
is modelled only as far as configuration is concerned: GPRs, backend and thread
configuration, ADC settings, MOP configuration, the replay buffer and semaphores. MOP
and REPLAY are expanded as described in TensixTile/TensixCoprocessor/MOPExpander.md and
REPLAY.md of the ISA documentation. Data movement and arithmetic are not modelled, no
instruction ever stalls, and RISC-V MMIO writes take effect in program order with Tensix
instructions.
"""

import re
import struct
import subprocess
from pathlib import Path

MASK32 = 0xFFFFFFFF
RETURN_ADDRESS = 0xFFFFFFF0
MARK_ADDRESS = 0xFFF80000
LOCAL_BASE, LOCAL_END = 0xFFB00000, 0xFFB08000
MOP_CFG_BASE, REGFILE_BASE, INSTRN_BASE, PC_BUF_BASE, MAILBOX_BASE, CFG_BASE = (
    0xFFB80000,
    0xFFE00000,
    0xFFE40000,
    0xFFE80000,
    0xFFEC0000,
    0xFFEF0000,
)
SEMAPHORE_WORD = 8
MODELLED = {
    0x01,
    0x03,
    0x04,
    0x45,
    0x48,
    0x50,
    0x51,
    0x54,
    0x58,
    0x59,
    0x5A,
    0x5C,
    0x5E,
    0xA3,
    0xA4,
    0xA5,
    0xB0,
    0xB2,
    0xB3,
    0xB4,
    0xB5,
    0xB6,
}
CONFIG_WRITERS_NOT_MODELLED = {0x5D: "CMPDMAREG", 0x68: "LOADREG", 0xB7: "STREAMWRCFG"}
MOP_COUNT_MASK = {"wormhole": 127, "blackhole": 1023}


def signed(value, bits=32):
    value &= (1 << bits) - 1
    return value - (1 << bits) if value >> (bits - 1) else value


def address_mode_fields(ops_header):
    """Return {opcode: (shift, width)} of the address modifier operand."""
    fields = {}
    text = re.sub(r"\\\n\s*", " ", ops_header)
    for code, body in re.findall(
        r"#define TT_OP_\w+\([^)]*\)\s*TT_OP\(\s*(0x[0-9a-fA-F]+),(.*)", text
    ):
        shifts = {
            name.lower(): int(shift)
            for name, shift in re.findall(r"\(\((\w+)\)\s*<<\s*(\d+)\)", body)
        }
        name = next(
            (n for n in shifts if re.fullmatch(r"(sfpu_)?addr_?mode?", n)), None
        )
        if name:
            above = [shift for shift in shifts.values() if shift > shifts[name]]
            fields[int(code, 16)] = (
                shifts[name],
                min(above, default=24) - shifts[name],
            )
    return fields


def expand_mop(word, mask_high, config, count_mask):
    """Return the instructions that a MOP instruction expands to on Wormhole or
    Blackhole."""
    get, is_nop = lambda index: config.get(index, 0), lambda insn: insn >> 24 == 0x02
    output = []
    if not word >> 23 & 1:
        mask, flags = (mask_high << 16) | (word & 0xFFFF), get(1)
        for index in range(((word >> 16) & 0x7F) + 1):
            if mask >> index & 1:
                output += [get(7)] + ([get(8)] if flags & 1 else [])
            else:
                output += (
                    [get(3)]
                    + ([get(4), get(5), get(6)] if flags & 2 else [])
                    + ([get(2)] if flags & 1 else [])
                )
        return output
    outer, inner = get(0) & count_mask, get(1) & count_mask
    start, end0, end1, loop, other, last, outer_last = (
        get(index) for index in range(2, 9)
    )
    flip = 0 if is_nop(other) else loop ^ other
    inner *= 1 if is_nop(other) else 2
    for j in range(outer):
        output += [] if is_nop(start) else [start]
        for i in range(inner):
            output.append(
                loop if i != inner - 1 else outer_last if j != outer - 1 else last
            )
            loop ^= flip
        output += [] if is_nop(end0) else [end0] if is_nop(end1) else [end0, end1]
    return output


def read_defines(metal, arch):
    """Return cfg fields, thread cfg fields, opcode names, GPR names and constants.

    Field tables map a word address to a list of (name, mask in place).
    """
    hw = metal / "tt_metal/hw/inc/internal/tt-1xx"
    path = hw / (
        "wormhole/wormhole_b0_defines/cfg_defines.h"
        if arch == "wormhole"
        else "blackhole/cfg_defines.h"
    )
    text = path.read_text()
    section, words, threads, constants = None, {}, {}, {}
    for line in text.splitlines():
        header = re.match(r"//\s*Registers for (\w+)", line)
        if header:
            section = header.group(1)
        entry = re.match(r"#define (\w+?)_ADDR32\s+(\d+)", line)
        if entry:
            target = threads if section == "THREAD" else words
            target.setdefault(int(entry.group(2)), []).append(entry.group(1))
        constant = re.match(
            r"#define (\w+(?:SIZE|BASE_ADDR32|SHAMT|MASK|ADDR32))\s+(0x[0-9a-fA-F]+|"
            r"\d+)",
            line,
        )
        if constant:
            constants[constant.group(1)] = int(constant.group(2), 0)
    for table in (words, threads):
        for address, labels in table.items():
            table[address] = [
                (label, constants[f"{label}_MASK"])
                for label in labels
                if f"{label}_MASK" in constants
            ]
    llk_name = "wormhole_b0" if arch == "wormhole" else "blackhole"
    llk = metal / f"tt_metal/tt-llk/tt_llk_{llk_name}/common/inc"
    opcodes = {
        int(code, 16): name
        for name, code in re.findall(
            r"#define TT_OP_(\w+)\([^)]*\)\s*\\?\s*TT_OP\(\s*\\?\s*(0x[0-9a-fA-F]+)",
            (llk / "ckernel_ops.h").read_text(),
        )
    }
    gprs, struct_name = {}, None
    for line in (llk / "ckernel_gpr_map.h").read_text().splitlines():
        opened = re.match(r"struct (\w+)", line)
        struct_name = opened.group(1) if opened else struct_name
        entry = re.match(r"\s*constexpr static std::uint32_t (\w+)\s*=\s*(\d+);", line)
        if entry:
            gprs.setdefault(struct_name, {})[int(entry.group(2))] = entry.group(1)
    constants["MOP_COUNT_MASK"] = MOP_COUNT_MASK[arch]
    constants["ADDRESS_MODES"] = address_mode_fields(
        (llk / "ckernel_ops.h").read_text()
    )
    return words, threads, opcodes, gprs, constants


class Elf:
    """Loadable image, symbol table and source attribution of one linked kernel."""

    def __init__(self, path, toolchain):
        self.path, self.toolchain, self.frames = Path(path), Path(toolchain), {}
        data = self.path.read_bytes()
        (phoff,) = struct.unpack_from("<I", data, 28)
        phentsize, phnum = struct.unpack_from("<HH", data, 42)
        self.segments = []
        for index in range(phnum):
            kind, offset, vaddr, _, filesz, memsz = struct.unpack_from(
                "<6I", data, phoff + index * phentsize
            )
            if kind == 1 and memsz:
                self.segments.append(
                    (vaddr, data[offset : offset + filesz] + bytes(memsz - filesz))
                )
        listing = subprocess.run(
            [self.toolchain / "riscv-tt-elf-nm", path],
            check=True,
            capture_output=True,
            text=True,
        ).stdout
        self.symbols = {
            f[2]: int(f[0], 16)
            for f in (line.split() for line in listing.splitlines())
            if len(f) == 3
        }

    def source(self, pc):
        """Inlined call chain of pc, innermost first, as (function, file:line)."""
        if pc not in self.frames:
            text = subprocess.run(
                [
                    self.toolchain / "riscv-tt-elf-addr2line",
                    "-e",
                    self.path,
                    "-f",
                    "-i",
                    "-C",
                    hex(pc),
                ],
                check=True,
                capture_output=True,
                text=True,
            ).stdout.splitlines()
            self.frames[pc] = list(zip(text[0::2], text[1::2]))
        return self.frames[pc]


class Machine:
    """One TRISC with its own view of the coprocessor configuration."""

    def __init__(self, elf, constants, thread):
        self.elf, self.constants, self.thread = elf, constants, thread
        self.memory = {}
        for base, blob in elf.segments:
            for index, byte in enumerate(blob):
                self.memory[base + index] = byte
        self.registers = [0] * 32
        self.decoded = {}
        self.cfg, self.thread_cfg, self.gpr = {}, {}, [0] * 64
        self.mop, self.adc, self.replay = {}, {}, {}
        self.semaphores, self.other_mmio = [0] * 8, {}
        self.trace, self.breaks, self.unmodelled = [], [], set()
        self.loading, self.load_index, self.load_execute, self.mask_high = 0, 0, True, 0
        self.extra_address_bit = 0
        self.issued, self.address_modes, self.gpr_reads = [[]], [set()], [set()]

    def load(self, address, size):
        address &= MASK32
        if address >= CFG_BASE:
            word = self.cfg.get((address - CFG_BASE) >> 2, 0)
            return (word >> ((address & 3) * 8)) & ((1 << (8 * size)) - 1)
        if address >= MAILBOX_BASE:
            return 0
        if address >= PC_BUF_BASE:
            index = ((address - PC_BUF_BASE) >> 2) - SEMAPHORE_WORD
            return self.semaphores[index] if 0 <= index < 8 else 0
        if REGFILE_BASE <= address < INSTRN_BASE:
            self.gpr_reads[-1].add(((address - REGFILE_BASE) >> 2) & 63)
            return self.gpr[((address - REGFILE_BASE) >> 2) & 63]
        if LOCAL_END <= address:
            return self.other_mmio.get(address, 0)
        get = self.memory.get
        return sum(get(address + index, 0) << (8 * index) for index in range(size))

    def store(self, address, value, size):
        address &= MASK32
        value &= (1 << (8 * size)) - 1
        if address < LOCAL_END:
            for index in range(size):
                self.memory[address + index] = (value >> (8 * index)) & 0xFF
            return
        if MARK_ADDRESS <= address < MARK_ADDRESS + 4:
            self.trace.append(("mark", value))
            self.issued.append([])
            self.address_modes.append(set())
            self.gpr_reads.append(set())
        elif address >= CFG_BASE:
            index, shift = (address - CFG_BASE) >> 2, (address & 3) * 8
            mask = ((1 << (8 * size)) - 1) << shift
            self.cfg[index] = (self.cfg.get(index, 0) & ~mask) | (value << shift)
            self.trace.append(("cfg", index, value))
        elif address >= MAILBOX_BASE:
            self.trace.append(("mailbox", address - MAILBOX_BASE, value))
        elif address >= PC_BUF_BASE:
            index = ((address - PC_BUF_BASE) >> 2) - SEMAPHORE_WORD
            if 0 <= index < 8:
                self.semaphore(index, -1 if value & 1 else 1)
                self.trace.append(("sem", index, value))
        elif address >= INSTRN_BASE:
            self.tensix(value)
        elif address >= REGFILE_BASE:
            index = ((address - REGFILE_BASE) >> 2) & 63
            self.gpr[index] = value
            self.trace.append(("gpr", index, value))
        elif MOP_CFG_BASE <= address < MOP_CFG_BASE + 0x100:
            self.mop[(address - MOP_CFG_BASE) >> 2] = value
            self.trace.append(("mop_cfg", (address - MOP_CFG_BASE) >> 2, value))
        else:
            self.other_mmio[address] = value
            self.trace.append(("mmio", address, value))

    def semaphore(self, index, delta):
        self.semaphores[index] = max(0, min(15, self.semaphores[index] + delta))

    def cfg_base(self):
        state = (
            self.thread_cfg.get(self.constants["CFG_STATE_ID_StateID_ADDR32"], 0) & 1
        )
        return state * self.constants["CFG_STATE_SIZE"] * 4

    def tensix(self, word):
        self.trace.append(("insn", word))
        op = word >> 24
        if op == 0x03:
            self.mask_high = word & 0xFFFF
        elif op == 0x01:
            for expanded in expand_mop(
                word, self.mask_high, self.mop, self.constants["MOP_COUNT_MASK"]
            ):
                self.replay_stage(expanded)
        else:
            self.replay_stage(word)

    def replay_stage(self, word):
        if self.loading:
            self.replay[self.load_index] = word
            self.load_index, self.loading = (self.load_index + 1) & 31, self.loading - 1
            if self.load_execute:
                self.execute_tensix(word)
        elif word >> 24 != 0x04:
            self.execute_tensix(word)
        else:
            start, length = (word >> 14) & 31, (word >> 4) & 63
            assert length, "REPLAY with a count of zero"
            if word & 1:
                self.loading, self.load_index, self.load_execute = (
                    length,
                    start,
                    bool(word >> 1 & 1),
                )
            else:
                for index in range(length):
                    self.execute_tensix(self.replay[(start + index) & 31])

    def apply_address_mode(self, slot):
        """Record the slot in use. On Wormhole two bits select it, and the bias of the
        slot can move later uses to slots 4 to 7."""
        constants, bias = self.constants, 0
        if "ADDR_MOD_SET_Base_ADDR32" in constants:
            fixed = self.thread_cfg.get(constants["ADDR_MOD_SET_Base_ADDR32"], 0) & 1
            slot += 4 * (fixed | self.extra_address_bit)
            bias = (
                self.thread_cfg.get(
                    constants[f"ADDR_MOD_BIAS_SEC{slot}_BiasIncr_ADDR32"], 0
                )
                if self.thread == 1
                else 0
            )
        self.address_modes[-1].add(slot)
        if bias & 3:
            self.extra_address_bit ^= 1
        elif bias & constants.get("ADDR_MOD_BIAS_SEC0_BiasClear_MASK", 0):
            self.extra_address_bit = 0

    def record_use(self, op, body):
        if op in self.constants["ADDRESS_MODES"]:
            shift, width = self.constants["ADDRESS_MODES"][op]
            self.apply_address_mode((body >> shift) & ((1 << width) - 1))
        reads = self.gpr_reads[-1]
        if op in (0x58, 0x59, 0x5A, 0x5B, 0x5C, 0x5D):
            reads.update(
                {body & 63} if body >> 23 & 1 else {body & 63, (body >> 6) & 63}
            )
        elif op == 0xB0:
            source = (body >> 16) & 63
            reads.update(
                range(source & ~3, (source & ~3) + 4) if body >> 15 & 1 else {source}
            )
        elif op == 0x48:
            reads.update(
                range(body & 60, (body & 60) + 4)
                if (body >> 22) & 3 == 0
                else {body & 63}
            )
        elif op in (0x49, 0x60, 0x61, 0x62, 0x63, 0x64, 0x66):
            reads.update(
                {body & 63, *range((body >> 6) & 60, ((body >> 6) & 60) + 4)},
                {(body >> 15) & 63} if op in (0x49, 0x66) else (),
            )
        elif op == 0x67:
            reads.add((body >> 18) & 63)

    def execute_tensix(self, word):
        op, body = word >> 24, word & 0xFFFFFF
        self.issued[-1].append(word)
        self.record_use(op, body)
        if op in (0x01, 0x03, 0x04):
            raise AssertionError("MOP or REPLAY reached the backend")
        elif op == 0x45:
            half, payload = body & 0x7F, (body >> 8) & 0xFFFF
            if not body >> 7 & 1:
                index, shift = half >> 1, 16 * (half & 1)
                self.gpr[index] = (self.gpr[index] & ~(0xFFFF << shift) & MASK32) | (
                    payload << shift
                )
            else:
                self.unmodelled.add("SETDMAREG_signals")
        elif op in (0x58, 0x59, 0x5A, 0x5B, 0x5C):
            left = self.gpr[body & 63]
            right = (body >> 6) & 63 if body >> 23 & 1 else self.gpr[(body >> 6) & 63]
            if op == 0x5C:
                result = (
                    left << (right & 31)
                    if (body >> 18) & 31 == 0
                    else left >> (right & 31)
                )
            elif op == 0x5B:
                result = (left & right, left | right, left ^ right)[(body >> 18) & 31]
            else:
                result = {
                    0x58: left + right,
                    0x59: left - right,
                    0x5A: (left & 0xFFFF) * (right & 0xFFFF),
                }[op]
            self.gpr[(body >> 12) & 63] = result & MASK32
        elif op == 0xB0:
            source, address = (body >> 16) & 63, self.cfg_base() + (body & 0x7FFF)
            count = 4 if body >> 15 & 1 else 1
            for index in range(count):
                self.cfg[(address & ~(count - 1)) + index] = self.gpr[
                    (source & ~(count - 1)) + index
                ]
        elif 0xB3 <= op <= 0xB6:
            shift, mask, data = 8 * (op - 0xB3), (body >> 16) & 0xFF, (body >> 8) & 0xFF
            index = self.cfg_base() + (body & 0xFF)
            self.cfg[index] = (self.cfg.get(index, 0) & ~(mask << shift) & MASK32) | (
                (data & mask) << shift
            )
        elif op == 0xB1:
            self.gpr[(body >> 16) & 63] = self.cfg.get(
                self.cfg_base() + (body & 0xFFFF), 0
            )
        elif op == 0xB8:
            self.shift_mask(body)
        elif op == 0xB2:
            self.thread_cfg[(body >> 16) & 0xFF] = body & 0xFFFF
        elif op == 0x48:
            index = (
                self.cfg_base()
                + self.constants["THCON_CFGREG_BASE_ADDR32"]
                + ((body >> 6) & 0x3FF)
            )
            size, source, offset = (
                (body >> 22) & 3,
                self.gpr[body & 63],
                8 * ((body >> 18) & 3),
            )
            if (body >> 20) & 3 or size == 0:
                self.unmodelled.add("REG2FLOP_variant")
            else:
                mask = {1: MASK32, 2: 0xFFFF << offset, 3: 0xFF << offset}[size]
                self.cfg[index] = (self.cfg.get(index, 0) & ~mask & MASK32) | (
                    (source << (0 if size == 1 else offset)) & mask
                )
        elif op == 0x5E:
            for unit in range(3):
                if body >> (21 + unit) & 1:
                    self.adc[f"unit{unit}.x"] = body & 0x1FFFFF
        elif op in (0x51, 0x54):
            dims = {
                0x51: ("ch0.x", "ch0.y", "ch1.x", "ch1.y"),
                0x54: ("ch0.z", "ch0.w", "ch1.z", "ch1.w"),
            }[op]
            for unit in range(3):
                if body >> (21 + unit) & 1:
                    for index, name in enumerate(dims):
                        if body >> index & 1:
                            self.adc[f"unit{unit}.{name}"] = (
                                body >> (6 + 3 * index)
                            ) & 7
        elif op == 0x50:
            for unit in range(3):
                if body >> (21 + unit) & 1:
                    self.adc[
                        f"unit{unit}.ch{body >> 20 & 1}.{'xyzw'[body >> 18 & 3]}"
                    ] = (body & 0x3FFFF)
        elif op == 0xA3:
            for index in range(8):
                if body >> (2 + index) & 1:
                    self.semaphores[index] = (body >> 16) & 15
        elif op in (0xA4, 0xA5):
            for index in range(8):
                if body >> (2 + index) & 1:
                    self.semaphore(index, 1 if op == 0xA4 else -1)
        elif op in CONFIG_WRITERS_NOT_MODELLED:
            self.unmodelled.add(CONFIG_WRITERS_NOT_MODELLED[op])

    def shift_mask(self, body):
        """CFGSHIFTMASK on Blackhole, for the only combination of modes that has a known
        use: add the scratch word."""
        keep_old, operation, width, rotate, scratch, index = (
            body >> 23,
            (body >> 20) & 7,
            (body >> 15) & 31,
            (body >> 10) & 31,
            (body >> 8) & 3,
            body & 0xFF,
        )
        assert (keep_old, operation, width, rotate) == (1, 3, 31, 0)
        source = self.constants[
            f"SCRATCH_SEC{scratch if scratch < 3 else self.thread}_val_ADDR32"
        ]
        index += self.cfg_base()
        self.cfg[index] = (self.cfg.get(index, 0) + self.cfg.get(source, 0)) & MASK32

    def call(self, symbol, arguments=(), limit=2_000_000):
        """Call symbol. Return False if the instruction limit was reached."""
        registers = self.registers
        registers[1], registers[2], registers[3] = (
            RETURN_ADDRESS,
            LOCAL_END - 64,
            self.elf.symbols.get("__global_pointer$", 0),
        )
        for index, value in enumerate(arguments):
            registers[10 + index] = value & MASK32
        pc = self.elf.symbols[symbol]
        for _ in range(limit):
            if pc == RETURN_ADDRESS:
                return True
            pc = self.step(pc)
        return False

    def step(self, pc):
        word = self.decoded.get(pc)
        if word is None:
            word = self.decoded[pc] = self.load(pc, 4)
        x = self.registers
        if word & 3 != 3:
            self.tensix(((word >> 2) | (word << 30)) & MASK32)
            return pc + 4
        opcode, rd, f3, rs1, rs2, f7 = (
            word & 0x7F,
            word >> 7 & 31,
            word >> 12 & 7,
            word >> 15 & 31,
            word >> 20 & 31,
            word >> 25,
        )
        following = pc + 4
        if opcode == 0x13:
            a, immediate, shift = x[rs1], signed(word >> 20, 12), rs2
            if f3 == 0:
                value = a + immediate
            elif f3 == 1:
                if f7 == 0:
                    value = a << shift
                elif f7 == 0x30:
                    value = self.unary(a, rs2)
                elif f7 == 0x24:
                    value = a & ~(1 << shift)
                elif f7 == 0x14:
                    value = a | 1 << shift
                elif f7 == 0x34:
                    value = a ^ 1 << shift
                else:
                    raise NotImplementedError(hex(word))
            elif f3 == 2:
                value = int(signed(a) < immediate)
            elif f3 == 3:
                value = int(a < (immediate & MASK32))
            elif f3 == 4:
                value = a ^ immediate
            elif f3 == 5:
                if f7 == 0:
                    value = a >> shift
                elif f7 == 0x20:
                    value = signed(a) >> shift
                elif f7 == 0x30:
                    value = a >> shift | a << (32 - shift)
                elif f7 == 0x24:
                    value = a >> shift & 1
                elif word >> 20 == 0x698:
                    value = int.from_bytes(a.to_bytes(4, "little"), "big")
                elif word >> 20 == 0x287:
                    value = sum(0xFF << s for s in (0, 8, 16, 24) if a >> s & 0xFF)
                else:
                    raise NotImplementedError(hex(word))
            elif f3 == 6:
                value = a | immediate
            else:
                value = a & immediate
        elif opcode == 0x33:
            value = self.register_op(f7, f3, x[rs1], x[rs2], word, rs2)
        elif opcode == 0x03:
            raw = self.load(x[rs1] + signed(word >> 20, 12), 1 << (f3 & 3))
            value = signed(raw, 8 << f3) if f3 < 2 else raw
        elif opcode == 0x23:
            self.store(x[rs1] + signed((f7 << 5) | rd, 12), x[rs2], 1 << f3)
            return following
        elif opcode == 0x63:
            a, b = x[rs1], x[rs2]
            taken = (
                a == b,
                a != b,
                None,
                None,
                signed(a) < signed(b),
                signed(a) >= signed(b),
                a < b,
                a >= b,
            )[f3]
            offset = signed(
                (word >> 31) << 12
                | (word >> 7 & 1) << 11
                | (word >> 25 & 0x3F) << 5
                | (word >> 8 & 15) << 1,
                13,
            )
            return (pc + offset) & MASK32 if taken else following
        elif opcode == 0x37:
            value = word & 0xFFFFF000
        elif opcode == 0x17:
            value = pc + (word & 0xFFFFF000)
        elif opcode == 0x6F:
            offset = signed(
                (word >> 31) << 20
                | (word >> 12 & 0xFF) << 12
                | (word >> 20 & 1) << 11
                | (word >> 21 & 0x3FF) << 1,
                21,
            )
            value, following = following, (pc + offset) & MASK32
        elif opcode == 0x67:
            value, following = following, (x[rs1] + signed(word >> 20, 12)) & 0xFFFFFFFE
        elif opcode == 0x0F:
            return following
        elif opcode == 0x73:
            if word == 0x00100073:
                self.breaks.append((pc, len(self.trace)))
                return following
            value = 0
        elif opcode == 0x2F:
            address = x[rs1]
            value, operand, kind = self.load(address, 4), x[rs2], word >> 27
            updated = {
                0: value + operand,
                1: operand,
                4: value ^ operand,
                8: value | operand,
                12: value & operand,
            }[kind]
            self.store(address, updated, 4)
        else:
            raise NotImplementedError(f"{hex(word)} at {hex(pc)}")
        if rd:
            x[rd] = value & MASK32
        return following

    @staticmethod
    def unary(a, selector):
        if selector == 0:
            return 32 - a.bit_length()
        if selector == 1:
            return (a & -a).bit_length() - 1 if a else 32
        if selector == 2:
            return bin(a).count("1")
        return signed(a, 8 if selector == 4 else 16)

    @staticmethod
    def register_op(f7, f3, a, b, word, rs2):
        sa, sb, shift = signed(a), signed(b), b & 31
        if f7 == 0:
            return (
                a + b,
                a << shift,
                int(sa < sb),
                int(a < b),
                a ^ b,
                a >> shift,
                a | b,
                a & b,
            )[f3]
        if f7 == 0x20:
            return {0: a - b, 5: sa >> shift, 4: a ^ ~b, 6: a | ~b, 7: a & ~b}[f3]
        if f7 == 1:
            if f3 == 0:
                return a * b
            if f3 == 1:
                return (sa * sb) >> 32
            if f3 == 2:
                return (sa * b) >> 32
            if f3 == 3:
                return (a * b) >> 32
            if b == 0:
                return MASK32 if f3 in (4, 5) else a
            if f3 == 4:
                return int(abs(sa) // abs(sb)) * (1 if (sa < 0) == (sb < 0) else -1)
            if f3 == 5:
                return a // b
            return (abs(sa) % abs(sb)) * (-1 if sa < 0 else 1) if f3 == 6 else a % b
        if f7 == 0x10:
            return (a << (f3 >> 1)) + b
        if f7 == 5:
            return {4: min(sa, sb), 5: min(a, b), 6: max(sa, sb), 7: max(a, b)}[f3]
        if f7 == 4 and f3 == 4 and rs2 == 0:
            return a & 0xFFFF
        if f7 == 0x30:
            return (
                a << shift | a >> (32 - shift)
                if f3 == 1
                else a >> shift | a << (32 - shift)
            )
        if f7 == 0x24:
            return a & ~(1 << shift) if f3 == 1 else a >> shift & 1
        if f7 == 0x14:
            return a | 1 << shift
        if f7 == 0x34:
            return a ^ 1 << shift
        raise NotImplementedError(hex(word))

    def state(self):
        """Configuration left behind, keyed by kind and index."""
        result = {("cfg", k): v for k, v in self.cfg.items()}
        result.update({("thread_cfg", k): v for k, v in self.thread_cfg.items()})
        result.update({("gpr", k): v for k, v in enumerate(self.gpr)})
        result.update({("mop", k): v for k, v in self.mop.items()})
        result.update({("adc", k): v for k, v in self.adc.items()})
        result.update({("replay", k): v for k, v in self.replay.items()})
        return result
