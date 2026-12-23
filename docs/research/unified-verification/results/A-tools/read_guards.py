#!/usr/bin/env python3
"""Reduce coprocessor state to what the instructions of one operation can observe.

A configuration bit can only change a result if a later instruction reads it. The ISA
functional models say when that is. `effective_state` keeps the bits that the issued
instructions read and maps data formats that the matrix unit cannot tell apart to one
value. Two states with equal results are interchangeable for the operation, apart from
what it leaves behind. Rules, with the page of TensixTile/TensixCoprocessor that
justifies each:

- Address modifier slots and GPRs: only those that an issued instruction selects or
  reads.
- Unpacker registers: only if an UNPACR for that unpacker reads L1 (UNPACR_Regular.md).
- Tile descriptor ZDim: only for BFP input or when the W counter can be nonzero
  (UNPACR_Regular.md, NumRows and FirstDatum). 0 counts as 1.
- SrcA and SrcB format of the matrix unit: only the exponent style and truncation class
  (MatrixUnit.md TruncateSrc; the format switch in ELWADD.md, MVMUL.md, GMPOOL.md,
  MOVA2D.md, MOVB2D.md), only if an instruction reads that source, and on Blackhole only
  while implied formats are disabled.
- Registers of packers 1 to 3: only if a PACR selects that packer (PACR.md).
- Exp_section_size: only if bit 1 of Out_data_format is set
  (Packers/OutputAddressGenerator.md).

Everything else is kept, so state that no rule covers counts as observable.
"""

import re

BFP_FORMATS = {2, 3, 6, 7, 11, 15}
SOURCE_FORMAT_CLASSES = {
    **dict.fromkeys((1, 2, 10, 14), "FP16"),
    **dict.fromkeys((3, 11), "FP16 short"),
    4: "TF32",
}
ARITHMETIC = {"ELWADD", "ELWSUB", "ELWMUL", "MVMUL", "DOTPV", "GAPOOL", "GMPOOL"}
SOURCE_READERS = {
    "SrcA": ARITHMETIC
    | {"MOVA2D", "MOVB2D", "MOVD2A", "MOVD2B", "MOVB2A", "MOVDBGA2D"},
    "SrcB": ARITHMETIC | {"MOVB2D", "MOVD2B", "MOVB2A"},
}
PACKER_REGISTERS = {"THCON_SEC0_REG8_": 1, "THCON_SEC1_REG1_": 2, "THCON_SEC1_REG8_": 3}
ADC_WRITERS = {"SETADC": 0x50, "SETADCZW": 0x54, "INCADCZW": 0x55}


def reading_unpackers(issued):
    """Return the unpackers that fetch datums from L1 in a list of instruction words."""
    return {
        word >> 23 & 1 for word in issued if word >> 24 == 0x42 and not word & 0x2002
    }


def selected_packers(issued, arch):
    """Return the packers that a list of instruction words gives work to."""
    if arch != "wormhole":
        return {0}
    masks = {(word >> 8 & 15) or 1 for word in issued if word >> 24 == 0x41}
    return {packer for packer in range(4) if any(mask >> packer & 1 for mask in masks)}


def w_counter_in_use(state, issued, unit):
    """Tell whether the channel 0 W counter of an ADC unit can be nonzero while the
    instructions run."""
    if state.get(("adc", f"unit{unit}.ch0.w"), 0):
        return True
    for word in issued:
        op, body = word >> 24, word & 0xFFFFFF
        if not body >> (21 + unit) & 1:
            continue
        if (
            op == ADC_WRITERS["SETADC"]
            and not body >> 20 & 1
            and body >> 18 & 3 == 3
            and body & 0x3FFFF
        ):
            return True
        if op == ADC_WRITERS["SETADCZW"] and body >> 1 & 1 and body >> 9 & 7:
            return True
        if op == ADC_WRITERS["INCADCZW"] and body >> 9 & 7:
            return True
    return False


def implied_format_disabled(state, issued, constants, source):
    """Tell whether Blackhole can take the format of a source register from
    configuration during the instructions."""
    address = constants.get(f"DISABLE_IMPLIED_{source.upper()}_FMT_Base_ADDR32")
    if address is None:
        return True
    written = any(
        word >> 24 == 0xB2 and word >> 16 & 0xFF == address and word & 1
        for word in issued
    )
    return bool(state.get(("thread_cfg", address), 0) & 1) or written


def effective_descriptor(state, issued, index, base, unit):
    """Return the fields of one word of an unpacker tile descriptor, without ZDim if the
    unpacker does not use it."""
    value = state.get(("cfg", index), 0)
    if index == base:
        return {
            "InDataFormat": value & 15,
            "descriptor flags": value >> 4 & 0xFFF,
            "XDim": value >> 16,
        }
    if index != base + 1:
        return {"descriptor": value}
    uses_depth = state.get(("cfg", base), 0) & 15 in BFP_FORMATS or w_counter_in_use(
        state, issued, unit
    )
    return {
        "YDim": value & 0xFF,
        "ZDim": (value >> 16 & 0xFF or 1) if uses_depth else None,
    }


def effective_field(name, value, state, issued, mnemonics, constants):
    """Return a matrix unit or packer field as the instructions see it, or None if they
    do not read it."""
    source = re.fullmatch(r"ALU_FORMAT_SPEC_REG\d_(SrcA|SrcB)", name)
    if source:
        read = mnemonics & SOURCE_READERS[source.group(1)] and implied_format_disabled(
            state, issued, constants, source.group(1)
        )
        return SOURCE_FORMAT_CLASSES.get(value, "BF16") if read else None
    if name.endswith("_Exp_section_size"):
        formats = state.get(
            (
                "cfg",
                constants[name.replace("Exp_section_size", "Out_data_format_ADDR32")],
            ),
            0,
        )
        return value if formats >> 5 & 1 else None
    return value


def effective_word(index, state, issued, names, arch, thread):
    """Return {field: value} for the fields of a configuration word, None for a field
    that is not read."""
    words, _, opcodes, _, constants = names
    value, fields = state.get(("cfg", index), 0), words.get(index, [])
    if thread == "unpack":
        for unit in (0, 1):
            base = constants[f"THCON_SEC{unit}_REG0_TileDescriptor_ADDR32"]
            if base <= index < base + 4:
                return (
                    effective_descriptor(state, issued, index, base, unit)
                    if unit in reading_unpackers(issued)
                    else {}
                )
    mnemonics, packers, unpackers = (
        {opcodes.get(word >> 24) for word in issued},
        selected_packers(issued, arch),
        reading_unpackers(issued),
    )
    observed, named = {}, 0
    for name, mask in fields:
        named |= mask
        unit = re.match(r"(?:THCON_SEC|UNP)([01])_", name)
        packer = next(
            (
                number
                for prefix, number in PACKER_REGISTERS.items()
                if name.startswith(prefix)
            ),
            0,
        )
        if (thread == "unpack" and unit and int(unit.group(1)) not in unpackers) or (
            thread == "pack" and packer not in packers
        ):
            continue
        observed[name] = effective_field(
            name,
            (value & mask) >> ((mask & -mask).bit_length() - 1),
            state,
            issued,
            mnemonics,
            constants,
        )
    return {**observed, "?": value & ~named}


def effective_state(state, keys, issued, address_modes, gpr_reads, names, arch, thread):
    """Return {(kind, index): {field: observable value}} for the registers `keys`. A
    register or field that is not read is absent or None."""
    threads, result = names[1], {}
    for key in keys:
        kind, index = key
        value = state.get(key, 0)
        if kind == "gpr":
            result[key] = {"?": value} if index in gpr_reads else {}
        elif kind == "thread_cfg":
            fields = threads.get(index, [])
            slots = {
                int(slot)
                for name, _ in fields
                for slot in re.findall(r"ADDR_MOD_(?:AB|DST|BIAS|PACK)_SEC(\d)", name)
            }
            rest = value & ~sum(mask for _, mask in fields)
            result[key] = (
                {}
                if slots and not slots & address_modes
                else {**{name: value & mask for name, mask in fields}, "?": rest}
            )
        elif kind == "cfg":
            result[key] = effective_word(index, state, issued, names, arch, thread)
        elif kind == "adc":
            result[key] = {"?": value}
    return result
