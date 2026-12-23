#!/usr/bin/env python3
"""Vary one parameter of a hooked LLK operation at a time and compare hardware effect
with sanitizer verdict.

For a parameter p with base value b and alternative a, four kernels are run
(C configure, I init, X execute):

- base: C(b) I(b) X(b)
- consistent: C(a) I(a) X(a)
- stale_init: C(a) I(b) X(a), the init belongs to the old value
- stale_config: C(b) I(a) X(a), the configuration belongs to the old value. Operand
  parameters only.

"stale_state" is the configuration that differs from the consistent run when execute
starts. If it is empty, the omitted step would have programmed nothing different, for
these two values.

"observable_state" keeps only what execute can observe under the rules in
read_guards.py, and compares the instructions that execute issues instead of the MOP
configuration and the replay buffer. The verdicts use it:

- detected: observable and reported
- missed: observable and silent
- spurious: not observable but reported
- agree_ok: not observable and silent

Two further experiments cover
reconfigure after init and state left behind for the next operation.

Usage: run_hook_experiments.py --metal DIR --sfpi DIR --work DIR --out JSON
"""

import argparse
import json
import re
from pathlib import Path

import read_guards
import tensix_trace
import trisc_build

CB = {name: index for index, name in enumerate(trisc_build.CIRCULAR_BUFFERS)}
OPERAND_ALTERNATIVES = [
    "same_family_format",
    "l1_format",
    "num_faces",
    "face_r_dim",
    "one_face",
    "page_size",
    "narrow",
]
NONE, DEFAULT = "EltwiseBinaryReuseDestType::NONE", "PackMode::Default"


def operand(alternatives=OPERAND_ALTERNATIVES, base="base"):
    return {"operand": True, "values": [base, *alternatives]}


def flag(*values):
    return {"operand": False, "values": list(values)}


BFP8_OPERAND = operand(["bfp8_two_faces", "bfp8_short_faces"], "same_family_format")
UNPACK_CONFIG = "llk_unpack_hw_configure<false>({a}, {b});"
MATH_CONFIG = "llk_math_hw_configure<false>({a}, {b});"
PACK_CONFIG = "llk_pack_hw_configure<false>({o}); llk_pack_dest_init<false>({o});"
BCAST = [f"BroadcastType::{b}" for b in ("NONE", "COL", "ROW", "SCALAR")]
DIMS = [f"ReduceDim::{d}" for d in ("REDUCE_ROW", "REDUCE_COL", "REDUCE_SCALAR")]
POOLS = [f"PoolType::{p}" for p in ("SUM", "AVG", "MAX")]

FAMILIES = {
    "unpack_unary": {
        "thread": "unpack",
        "includes": ["llk_unpack_A_api.h"],
        "config": UNPACK_CONFIG.replace("{b}", "{a}"),
        "init": "llk_unpack_A_init<{bcast}, {acc}, {reuse}, {to_dest}>({faces}, "
        "{within}, {a});",
        "execute": "llk_unpack_A<{bcast}, {acc}, {reuse}, {to_dest}>({a}, 0);",
        "params": {
            "a": operand(),
            "bcast": flag(*BCAST),
            "acc": flag("false", "true"),
            "reuse": flag(
                NONE,
                "EltwiseBinaryReuseDestType::DEST_TO_SRCA",
                "EltwiseBinaryReuseDestType::DEST_TO_SRCB",
            ),
            "to_dest": flag("false", "true"),
            "faces": flag("0", "1"),
            "within": flag("0", "1"),
        },
    },
    "unpack_unary_acc": {
        "thread": "unpack",
        "includes": ["llk_unpack_A_api.h"],
        "config": UNPACK_CONFIG.replace("{b}", "{a}"),
        "init": "llk_unpack_A_init<{bcast}, true, {reuse}, false>(0, 0, {a});",
        "execute": "llk_unpack_A<{bcast}, true, {reuse}, false>({a}, 0);",
        "params": {
            "reuse": flag(
                NONE,
                "EltwiseBinaryReuseDestType::DEST_TO_SRCA",
                "EltwiseBinaryReuseDestType::DEST_TO_SRCB",
            ),
            "bcast": flag(*BCAST[:2]),
            "a": operand(["same_family_format"]),
        },
    },
    "unpack_unary_32bit": {
        "thread": "unpack",
        "includes": ["llk_unpack_A_api.h"],
        "fp32_dest": True,
        "unpack_to_dest": True,
        "config": "llk_unpack_hw_configure<true>({a}, {a});",
        "init": "llk_unpack_A_init<BroadcastType::NONE, false, "
        + NONE
        + ", {to_dest}>({faces}, 0, {a});",
        "execute": "llk_unpack_A<BroadcastType::NONE, false, "
        + NONE
        + ", {to_dest}>({a}, 0);",
        "params": {
            "to_dest": flag("true", "false"),
            "faces": flag("0", "1"),
            "a": operand(["base", "same_family_format"], "float32"),
        },
    },
    "unpack_unary_bcast_col": {
        "thread": "unpack",
        "includes": ["llk_unpack_A_api.h"],
        "config": UNPACK_CONFIG,
        "init": "llk_unpack_A_init<BroadcastType::COL, false>(0, 0, {b});",
        "execute": "llk_unpack_A<BroadcastType::COL, false>({b}, 0);",
        "params": {"b": operand(), "a": operand()},
    },
    "unpack_binary": {
        "thread": "unpack",
        "includes": ["llk_unpack_AB_api.h"],
        "config": UNPACK_CONFIG,
        "init": "llk_unpack_AB_init<{bcast}>({a}, {b}, {transpose});",
        "execute": "llk_unpack_AB<{bcast}>({a}, {b}, 0, 0);",
        "params": {
            "a": operand(),
            "b": operand(),
            "bcast": flag(*BCAST),
            "transpose": flag(
                "ckernel::Transpose::None",
                "ckernel::Transpose::IntraFace",
                "ckernel::Transpose::InterFace",
                "ckernel::Transpose::Both",
            ),
        },
    },
    "unpack_matmul": {
        "thread": "unpack",
        "includes": ["llk_unpack_AB_matmul_api.h"],
        "config": UNPACK_CONFIG,
        "init": "llk_unpack_AB_matmul_init({b}, {a}, {transpose}, {ct}, {rt}, {kt});",
        "execute": "llk_unpack_AB_matmul({b}, {a}, 0, 0, {ct}, {rt}, {kt});",
        "params": {
            "a": operand(),
            "b": operand(),
            "transpose": flag("0", "1"),
            "ct": flag("2", "4", "1"),
            "rt": flag("1", "2", "4"),
            "kt": flag("1", "3"),
        },
    },
    "unpack_tilize": {
        "thread": "unpack",
        "includes": ["llk_unpack_tilize_api.h"],
        "config": UNPACK_CONFIG.replace("{b}", "{a}"),
        "init": "llk_unpack_tilize_init({a}, {ct});",
        "execute": {
            "wormhole": "llk_unpack_tilize({a}, 0, {ct});",
            "blackhole": "llk_unpack_tilize({a}, 0);",
        },
        "uninit": "llk_unpack_tilize_uninit({a});",
        "params": {"a": operand(), "ct": flag("2", "4")},
    },
    "unpack_reduce": {
        "thread": "unpack",
        "includes": ["llk_unpack_AB_reduce_api.h"],
        "config": UNPACK_CONFIG,
        "init": "llk_unpack_AB_reduce_init<{pool}, {dim}>({a}, {b});",
        "execute": "llk_unpack_AB_reduce<{pool}, {dim}>({a}, {b}, 0, 0);",
        "params": {
            "a": operand(),
            "b": operand(),
            "pool": flag(POOLS[2], POOLS[0], POOLS[1]),
            "dim": flag(DIMS[1], DIMS[0], DIMS[2]),
        },
    },
    "unpack_reduce_row": {
        "thread": "unpack",
        "includes": ["llk_unpack_AB_reduce_api.h"],
        "config": UNPACK_CONFIG,
        "init": "llk_unpack_AB_reduce_init<{pool}, ReduceDim::REDUCE_ROW>({a}, {b});",
        "execute": "llk_unpack_AB_reduce<{pool}, ReduceDim::REDUCE_ROW>({a}, {b}, 0, "
        "0);",
        "params": {
            "pool": flag(POOLS[2], POOLS[0], POOLS[1]),
            "a": operand(["num_faces"]),
            "b": operand(["num_faces"]),
        },
    },
    "unpack_unary_bfp8": {
        "thread": "unpack",
        "includes": ["llk_unpack_A_api.h"],
        "config": UNPACK_CONFIG.replace("{b}", "{a}"),
        "init": "llk_unpack_A_init<BroadcastType::NONE, false, "
        + NONE
        + ", false>(0, 0, {a});",
        "execute": "llk_unpack_A<BroadcastType::NONE, false, "
        + NONE
        + ", false>({a}, 0);",
        "params": {"a": BFP8_OPERAND},
    },
    "unpack_binary_bfp8": {
        "thread": "unpack",
        "includes": ["llk_unpack_AB_api.h"],
        "config": UNPACK_CONFIG,
        "init": "llk_unpack_AB_init<BroadcastType::NONE>({a}, {b}, "
        "ckernel::Transpose::None);",
        "execute": "llk_unpack_AB<BroadcastType::NONE>({a}, {b}, 0, 0);",
        "params": {"a": BFP8_OPERAND, "b": BFP8_OPERAND},
    },
    "unpack_matmul_bfp8": {
        "thread": "unpack",
        "includes": ["llk_unpack_AB_matmul_api.h"],
        "config": UNPACK_CONFIG,
        "init": "llk_unpack_AB_matmul_init({b}, {a}, 0, 2, 1, 1);",
        "execute": "llk_unpack_AB_matmul({b}, {a}, 0, 0, 2, 1, 1);",
        "params": {"a": BFP8_OPERAND, "b": BFP8_OPERAND},
    },
    "unpack_reduce_bfp8": {
        "thread": "unpack",
        "includes": ["llk_unpack_AB_reduce_api.h"],
        "config": UNPACK_CONFIG,
        "init": "llk_unpack_AB_reduce_init<PoolType::MAX, ReduceDim::REDUCE_COL>({a},"
        " {b});",
        "execute": "llk_unpack_AB_reduce<PoolType::MAX, ReduceDim::REDUCE_COL>({a}, "
        "{b}, 0, 0);",
        "params": {"a": BFP8_OPERAND, "b": BFP8_OPERAND},
    },
    "math_binary": {
        "thread": "math",
        "includes": ["llk_math_binary_api.h"],
        "config": MATH_CONFIG,
        "init": "llk_math_eltwise_binary_init<{op}, {bcast}, {fidelity}, {reuse}>"
        "({a}, {b}, {acc});",
        "execute": "llk_math_eltwise_binary<{op}, {bcast}, false, {fidelity}, "
        "{reuse}>({a}, {b}, 0, true);",
        "params": {
            "a": operand([*OPERAND_ALTERNATIVES, "float16_a", "uint8"]),
            "b": operand(["same_family_format", "float16_a", "uint8"]),
            "op": flag(
                "EltwiseBinaryType::ELWADD",
                "EltwiseBinaryType::ELWSUB",
                "EltwiseBinaryType::ELWMUL",
            ),
            "bcast": flag(*BCAST),
            "fidelity": flag("MathFidelity::LoFi", "MathFidelity::HiFi4"),
            "reuse": flag(
                NONE,
                "EltwiseBinaryReuseDestType::DEST_TO_SRCA",
                "EltwiseBinaryReuseDestType::DEST_TO_SRCB",
            ),
            "acc": flag("0", "1"),
        },
    },
    "math_binary_mul": {
        "thread": "math",
        "includes": ["llk_math_binary_api.h"],
        "config": MATH_CONFIG,
        "init": "llk_math_eltwise_binary_init<EltwiseBinaryType::ELWMUL, "
        "BroadcastType::NONE, {fidelity}>({a}, {b}, {acc});",
        "execute": "llk_math_eltwise_binary<EltwiseBinaryType::ELWMUL, "
        "BroadcastType::NONE, false, {fidelity}>({a}, {b}, 0, true);",
        "params": {
            "a": operand(["num_faces"]),
            "b": operand(["num_faces"]),
            "fidelity": flag(
                "MathFidelity::HiFi4",
                "MathFidelity::LoFi",
                "MathFidelity::HiFi2",
                "MathFidelity::HiFi3",
            ),
            "acc": flag("0", "1"),
        },
    },
    "math_binary_dst_overload": {
        "thread": "math",
        "includes": ["llk_math_binary_api.h"],
        "config": MATH_CONFIG,
        "init": "llk_math_eltwise_binary_init<EltwiseBinaryType::ELWADD, "
        "BroadcastType::NONE, MathFidelity::LoFi>({a}, {b}, 0);",
        "execute": "llk_math_eltwise_binary<EltwiseBinaryType::ELWADD, "
        "BroadcastType::NONE, false, MathFidelity::LoFi>(0);",
        "params": {
            "a": operand(["num_faces", "face_r_dim", "one_face"]),
            "b": operand(["num_faces"]),
        },
    },
    "math_matmul": {
        "thread": "math",
        "includes": ["llk_math_matmul_api.h"],
        "config": MATH_CONFIG,
        "init": "llk_math_matmul_init<{fidelity}, {throttle}>({b}, {a}, {transpose}, "
        "{ct}, {rt});",
        "execute": "llk_math_matmul<{fidelity}, {throttle}>(0, {ct}, {rt});",
        "params": {
            "a": operand(
                [
                    "same_family_format",
                    "num_faces",
                    "face_r_dim",
                    "one_face",
                    "narrow",
                    "float16_a",
                ]
            ),
            "b": operand(
                [
                    "same_family_format",
                    "num_faces",
                    "face_r_dim",
                    "one_face",
                    "narrow",
                    "float16_a",
                ]
            ),
            "fidelity": flag(
                "MathFidelity::LoFi", "MathFidelity::HiFi2", "MathFidelity::HiFi4"
            ),
            "throttle": flag("0", "1"),
            "transpose": flag("0", "1"),
            "ct": flag("2", "4", "1"),
            "rt": flag("1", "2", "4"),
        },
    },
    "math_reduce": {
        "thread": "math",
        "includes": ["llk_math_reduce_api.h"],
        "config": MATH_CONFIG,
        "init": "llk_math_reduce_init<{pool}, {dim}, false, {fidelity}>({a}, {b});",
        "execute": "llk_math_reduce<{pool}, {dim}, false, {fidelity}>({a}, {b}, 0);",
        "params": {
            "a": operand(
                [
                    "same_family_format",
                    "num_faces",
                    "face_r_dim",
                    "one_face",
                    "narrow",
                    "float16_a",
                ]
            ),
            "b": operand(["same_family_format", "float16_a"]),
            "pool": flag(POOLS[2], POOLS[0], POOLS[1]),
            "dim": flag(DIMS[1], DIMS[0], DIMS[2]),
            "fidelity": flag("MathFidelity::LoFi", "MathFidelity::HiFi4"),
        },
    },
    "math_reduce_hifi_sum": {
        "thread": "math",
        "includes": ["llk_math_reduce_api.h"],
        "config": MATH_CONFIG,
        "init": "llk_math_reduce_init<PoolType::SUM, {dim}, false, "
        "MathFidelity::HiFi4>({a}, {b});",
        "execute": "llk_math_reduce<PoolType::SUM, {dim}, false, MathFidelity::HiFi4>"
        "({a}, {b}, 0);",
        "params": {
            "a": operand(["num_faces", "face_r_dim", "one_face", "narrow"]),
            "b": operand(["same_family_format", "float16_a"]),
            "dim": flag(DIMS[1], DIMS[0], DIMS[2]),
        },
    },
    "math_datacopy": {
        "thread": "math",
        "includes": ["llk_math_unary_datacopy_api.h"],
        "config": MATH_CONFIG.replace("{b}", "{a}"),
        "init": "llk_math_eltwise_unary_datacopy_init<{type}, false, {bcast}, "
        "{int_fpu}>({a});",
        "execute": "llk_math_eltwise_unary_datacopy<{type}, false, {bcast}, false>(0,"
        " {a});",
        "params": {
            "a": operand(
                [
                    "same_family_format",
                    "num_faces",
                    "face_r_dim",
                    "one_face",
                    "float16_a",
                    "uint8",
                ]
            ),
            "type": flag("DataCopyType::A2D", "DataCopyType::B2D"),
            "bcast": flag("BroadcastType::NONE"),
            "int_fpu": flag("false", "true"),
        },
    },
    "pack_tile": {
        "thread": "pack",
        "includes": ["llk_pack_tile_api.h"],
        "config": PACK_CONFIG,
        "init": "llk_pack_init<{mode}, {zero}>({o}, {tiles});",
        "execute": "llk_pack<false, false, {mode}>(0, {o});",
        "params": {
            "o": operand(),
            "mode": flag(DEFAULT),
            "zero": flag("false", "true"),
            "tiles": flag("1", "2"),
        },
    },
    "pack_tile_bfp8": {
        "thread": "pack",
        "includes": ["llk_pack_tile_api.h"],
        "config": PACK_CONFIG,
        "init": "llk_pack_init<PackMode::Default, false>({o});",
        "execute": "llk_pack<false, false, PackMode::Default>(0, {o});",
        "params": {"o": BFP8_OPERAND},
    },
    "pack_untilize": {
        "thread": "pack",
        "includes": ["llk_pack_untilize_api.h"],
        "config": PACK_CONFIG,
        "init": {
            "wormhole": "llk_pack_untilize_init<{ct}, {full}, {diagonal}, false, "
            "TILE_C_DIM, {dense}>({o});",
            "blackhole": "llk_pack_untilize_init<{ct}, {full}, false, false, "
            "TILE_C_DIM, {dense}>({o});",
        },
        "execute": {
            "wormhole": "llk_pack_untilize<{ct}, {full}, {diagonal}, false, "
            "TILE_C_DIM, 0, {dense}>(1, {o});",
            "blackhole": "llk_pack_untilize<{ct}, {full}, false, false, TILE_C_DIM, "
            "0, {dense}>(1, {o});",
        },
        "uninit": "llk_pack_untilize_uninit({o});",
        "params": {
            "o": operand(),
            "ct": flag("4", "2"),
            "full": flag("8", "4"),
            "diagonal": flag("false"),
            "dense": flag("false"),
        },
    },
}


class Harness:
    def __init__(self, metal, sfpi, work):
        self.metal, self.sfpi, self.work, self.cache = metal, sfpi, work, {}

    def run(self, arch, name, family, kernels):
        """Return {label: Run} for kernels {label: list of source text, one entry for
        each phase}."""
        body = []
        for index, phases in enumerate(kernels.values()):
            text = " ".join(
                f"MARK({number}); {phase}" for number, phase in enumerate(phases)
            )
            body.append(f"CASE case_{index}() {{ {text} MARK({len(phases)}); }}")
        elf_path, diagnostics = trisc_build.build(
            self.metal,
            self.sfpi,
            arch,
            family["thread"],
            "\n".join(body),
            self.work / arch / name,
            family["includes"],
            family.get("fp32_dest", False),
            family.get("unpack_to_dest", False),
        )
        if elf_path is None:
            raise RuntimeError(f"{arch}/{name}\n{diagnostics[:4000]}")
        elf = tensix_trace.Elf(elf_path, self.sfpi / "compiler/bin")
        return {
            label: Run(
                elf,
                arch,
                self.names(arch)[4],
                trisc_build.THREADS[family["thread"]],
                f"case_{index}",
            )
            for index, label in enumerate(kernels)
        }

    def names(self, arch):
        if arch not in self.cache:
            self.cache[arch] = tensix_trace.read_defines(self.metal, arch)
        return self.cache[arch]


class Run:
    """One kernel: configuration at each phase boundary, trace of each phase, and
    reports by phase number."""

    def __init__(self, elf, arch, constants, thread, symbol):
        self.arch = arch
        machine = tensix_trace.Machine(elf, constants, thread)
        assert machine.call("harness_reset")
        assert not machine.breaks
        self.states, store = {}, machine.store

        def observed_store(address, value, size):
            store(address, value, size)
            if address == tensix_trace.MARK_ADDRESS:
                self.states[value] = machine.state()

        machine.store = observed_store
        assert machine.call(symbol), f"{symbol} did not finish"
        marks = [
            index for index, event in enumerate(machine.trace) if event[0] == "mark"
        ]
        self.issued, self.address_modes, self.gpr_reads = (
            machine.issued[1:],
            machine.address_modes[1:],
            machine.gpr_reads[1:],
        )
        self.unmodelled = sorted(machine.unmodelled)
        self.sanitizer, self.asserts = [], []
        for pc, position in machine.breaks:
            frames, phase = elf.source(pc), sum(mark < position for mark in marks) - 1
            text = " ".join(frame for frame, _ in frames)
            if "llk::san" in text:
                field = re.search(
                    r"field_check<\(llk::san::ApiClass\)\d+, "
                    r"llk::san::(?:Operand<\(llk::san::Exu\)(\d)>::)?([\w:]+?)>",
                    text,
                )
                kind = (
                    "snapshot"
                    if "snapshot_assert" in text
                    else "seated" if "operation_seated" in text else "field"
                )
                self.sanitizer.append(
                    (
                        phase,
                        (
                            f"{kind}:{field.group(2)}"
                            if kind == "field" and field
                            else kind
                        ),
                    )
                )
            else:
                function = re.sub(
                    r"^.* (?=\w+$)", "", frames[0][0].split("(")[0].split("<")[0]
                )
                location = frames[0][1].split("/")[-1].split(" ")[0]
                self.asserts.append((phase, f"{function.split('::')[-1]}@{location}"))


SCRATCH_GPR = re.compile(r"TMP|PERF|DBG|TILE_OFFSET|OPERAND")


def describe(key, before, after, names, thread):
    words, threads, _, gprs, _ = names
    kind, index = key
    if kind in ("cfg", "thread_cfg"):
        fields = [
            name
            for name, mask in (words if kind == "cfg" else threads).get(index, [])
            if (before ^ after) & mask
        ]
        return f"{kind}[{index}] {'|'.join(dict.fromkeys(fields)) or '?'}"
    if kind == "gpr":
        owner = {"unpack": "p_gpr_unpack", "math": "p_gpr_math", "pack": "p_gpr_pack"}[
            thread
        ]
        name = gprs.get(owner, {}).get(index) or gprs.get("p_gpr", {}).get(index)
        return f"gpr[{index}] {name or '?'}"
    return f"{kind}[{index}]"


def observable_difference(run, reference, boundary, execute, names, thread):
    """Describe the register fields that differ at a phase boundary and that phase
    `execute` observes in either run."""
    keys = set(run.states[boundary]) | set(reference.states[boundary])
    left, right = (
        read_guards.effective_state(
            item.states[boundary],
            keys,
            item.issued[execute],
            item.address_modes[execute],
            item.gpr_reads[execute],
            names,
            run.arch,
            thread,
        )
        for item in (run, reference)
    )
    text = []
    for key in sorted(left, key=str):
        ours, theirs = left[key], right[key]
        fields = [
            name
            for name in dict.fromkeys([*ours, *theirs])
            if ours.get(name) != theirs.get(name)
        ]
        if fields:
            text.append(
                describe(key, 0, 0, names, thread)
                if key[0] == "gpr"
                else f"{key[0]}[{key[1]}] {'|'.join(fields)}"
            )
    text = [t for t in text if not SCRATCH_GPR.search(t)]
    return text + (
        ["issued instructions"]
        if run.issued[execute] != reference.issued[execute]
        else []
    )


def difference(run, reference, boundary, names, thread):
    """Describe how the configuration at a phase boundary differs from the reference."""
    left, right = run.states[boundary], reference.states[boundary]
    changed = [
        k
        for k in sorted(set(left) | set(right), key=str)
        if left.get(k, 0) != right.get(k, 0)
    ]
    text = [
        describe(k, left.get(k, 0), right.get(k, 0), names, thread)
        for k in changed
        if k[0] not in ("mop", "replay")
    ]
    words = sum(k[0] in ("mop", "replay") for k in changed)
    return [t for t in text if not SCRATCH_GPR.search(t)] + (
        [f"MOP/replay ({words} words)"] if words else []
    )


def template(family, phase, arch, values):
    text = family[phase]
    return (text[arch] if isinstance(text, dict) else text).format(**values)


def base_values(family):
    return {
        p: (CB[s["values"][0]] if s["operand"] else s["values"][0])
        for p, s in family["params"].items()
    }


def phases(family, arch, config, init, execute):
    return [
        template(family, "config", arch, config),
        template(family, "init", arch, init),
        template(family, "execute", arch, execute),
    ]


def judge(observable, reported):
    return {
        (True, True): "detected",
        (True, False): "missed",
        (False, True): "spurious",
        (False, False): "agree_ok",
    }[bool(observable), bool(reported)]


def scenario(run, reference, names, thread, boundary):
    """Compare a kernel with the consistent one at the boundary before execute, the last
    phase."""
    execute = boundary
    stale = difference(run, reference, boundary, names, thread)
    observable = observable_difference(run, reference, boundary, execute, names, thread)
    sanitizer = [text for phase, text in run.sanitizer if phase == execute]
    asserts = [text for phase, text in run.asserts]
    return {
        "stale_state": stale,
        "observable_state": observable,
        "sanitizer": sanitizer,
        "asserts": asserts,
        "verdict": judge(observable, sanitizer),
        "assert_verdict": judge(observable, asserts),
    }


def parameter_experiments(harness, arch, name, family):
    names, thread, base = harness.names(arch), family["thread"], base_values(family)
    kernels, variants = {"base": phases(family, arch, base, base, base)}, []
    for parameter, spec in family["params"].items():
        for value in spec["values"][1:]:
            changed = {**base, parameter: CB[value] if spec["operand"] else value}
            variants.append((parameter, spec, value))
            kernels[parameter, value, "consistent"] = phases(
                family, arch, changed, changed, changed
            )
            kernels[parameter, value, "stale_init"] = phases(
                family, arch, changed, base, changed
            )
            if spec["operand"]:
                kernels[parameter, value, "stale_config"] = phases(
                    family, arch, base, changed, changed
                )
    runs, rows = harness.run(arch, name, family, kernels), []
    marker = {p: "\x00" for p in base}
    for parameter, spec, value in variants:
        good = runs[parameter, value, "consistent"]
        stated = template(family, "execute", arch, marker) != template(
            family, "execute", arch, {**marker, parameter: "\x01"}
        )
        row = {
            "operation": name,
            "parameter": parameter,
            "from": spec["values"][0],
            "to": value,
            "is_operand": spec["operand"],
            "execute_call_names_parameter": stated,
            "consistent_reports": good.sanitizer,
            "consistent_asserts": good.asserts,
            "issued_instructions_depend_on_parameter": runs["base"].issued[2]
            != good.issued[2],
        }
        for kind in ("stale_init", "stale_config"):
            if (parameter, value, kind) in runs:
                row[kind] = scenario(
                    runs[parameter, value, kind], good, names, thread, 2
                )
        rows.append(row)
    return {
        "base_reports": runs["base"].sanitizer,
        "base_asserts": runs["base"].asserts,
        "unmodelled": runs["base"].unmodelled,
        "rows": rows,
    }


RECONFIGURE = {
    "unpack": {
        "srca_ignore": (
            "a",
            "llk_unpack_reconfig_data_format_srca<false, p_dim_stride_target::IGNORE>"
            "({new});",
        ),
        "srca_face_row_major": (
            "a",
            "llk_unpack_reconfig_data_format_srca<false, "
            "p_dim_stride_target::FACE_ROW_MAJOR>({new});",
        ),
        "srca_two_operand": (
            "a",
            "llk_unpack_reconfig_data_format_srca<false, p_dim_stride_target::IGNORE>"
            "({old}, {new});",
        ),
        "srcb_two_operand": (
            "b",
            "llk_unpack_reconfig_data_format_srcb<false, p_dim_stride_target::IGNORE>"
            "({old}, {new});",
        ),
    },
    "math": {
        "srca": ("a", "llk_math_reconfig_data_format_srca<false>({new});"),
        "srcb": ("b", "llk_math_reconfig_data_format_srcb<false>({new});"),
    },
    "pack": {
        "single": ("o", "llk_pack_reconfig_data_format<false>({new});"),
        "two_operand": ("o", "llk_pack_reconfig_data_format<false>({old}, {new});"),
    },
}
RECONFIGURED_FAMILIES = [
    "unpack_unary",
    "unpack_unary_bfp8",
    "unpack_binary",
    "unpack_binary_bfp8",
    "unpack_matmul",
    "unpack_matmul_bfp8",
    "unpack_tilize",
    "unpack_reduce",
    "unpack_reduce_bfp8",
    "math_binary",
    "math_matmul",
    "math_reduce",
    "math_datacopy",
    "pack_tile",
    "pack_tile_bfp8",
    "pack_untilize",
]


def reconfigure_experiments(harness, arch, name, family):
    """Configure and init for the old operand, reconfigure to the new one, execute the
    new one, with and without a second init."""
    names, thread, base = harness.names(arch), family["thread"], base_values(family)
    kernels = {}
    for label, (parameter, call) in RECONFIGURE[thread].items():
        if parameter not in family["params"]:
            continue
        for value in family["params"][parameter]["values"][1:]:
            changed = {**base, parameter: CB[value]}
            configure, init_old, _ = phases(family, arch, base, base, base)
            good = phases(family, arch, changed, changed, changed)
            step = call.format(old=base[parameter], new=changed[parameter])
            if parameter == "a" and "b" not in family["params"]:
                step += call.replace("srca", "srcb").format(
                    old=base[parameter], new=changed[parameter]
                )
            kernels[label, value, "consistent"] = [good[0], "", "", good[1], good[2]]
            kernels[label, value, "without_init"] = [
                configure,
                init_old,
                step,
                "",
                good[2],
            ]
            kernels[label, value, "with_init"] = [
                configure,
                init_old,
                step,
                good[1],
                good[2],
            ]
    runs = harness.run(arch, f"{name}_reconfigure", family, kernels)
    return [
        {
            "operation": name,
            "reconfigure": label,
            "to": value,
            "scenario": kind,
            **scenario(run, runs[label, value, "consistent"], names, thread, 4),
        }
        for (label, value, kind), run in runs.items()
        if kind != "consistent"
    ]


UNINIT = {
    "unpack_tilize": "llk_unpack_tilize_uninit({a});",
    "unpack_unary": "llk_unpack_A_uninit<{bcast}>();",
    "math_datacopy": "llk_math_eltwise_unary_datacopy_uninit<{bcast}, false>();",
    "math_reduce": "llk_math_reduce_uninit();",
    "pack_untilize": "llk_pack_untilize_uninit({o});",
    "unpack_unary_transpose": "llk_unpack_A_uninit<{bcast}>();",
}


def residue_experiments(harness, arch, thread):
    """State that a finished operation leaves behind for the next one, with and without
    its uninit.

    The reference runs the second operation twice, so both kernels start it in the same
    unpacker context.
    """
    names = harness.names(arch)
    families = {
        n: f
        for n, f in FAMILIES.items()
        if f["thread"] == thread
        and n in RECONFIGURED_FAMILIES
        and not n.endswith("_bfp8")
    }
    shared = {
        "thread": thread,
        "includes": sorted({i for f in families.values() for i in f["includes"]}),
    }
    variants = {n: (f, base_values(f)) for n, f in families.items()}
    if thread == "unpack":
        unary = FAMILIES["unpack_unary"]
        variants["unpack_unary_transpose"] = (
            unary,
            {**base_values(unary), "acc": "true", "faces": "1", "within": "1"},
        )
    kernels = {}
    for after, (after_family, after_values) in variants.items():
        configure = template(after_family, "config", arch, after_values)
        second = [
            template(after_family, "init", arch, after_values),
            template(after_family, "execute", arch, after_values),
        ]
        kernels["", after, "reference"] = [configure, *second, "", *second]
        for before, (family, values) in variants.items():
            first = [
                template(family, "init", arch, values),
                template(family, "execute", arch, values),
            ]
            kernels[before, after, "without_uninit"] = [configure, *first, "", *second]
            if before in UNINIT:
                kernels[before, after, "with_uninit"] = [
                    configure,
                    *first,
                    UNINIT[before].format(**values),
                    *second,
                ]
    runs = harness.run(arch, f"{thread}_residue", shared, kernels)
    return [
        {
            "before": before,
            "after": after,
            "scenario": kind,
            "residue": difference(run, runs["", after, "reference"], 5, names, thread),
            "observable_residue": observable_difference(
                run, runs["", after, "reference"], 5, 5, names, thread
            ),
            "sanitizer": run.sanitizer,
        }
        for (before, after, kind), run in runs.items()
        if before
    ]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("--metal", "--sfpi", "--work", "--out"):
        parser.add_argument(option, type=Path, required=True)
    parser.add_argument("--only")
    args = parser.parse_args()
    harness, report = Harness(args.metal, args.sfpi, args.work), {}
    for arch in ("wormhole", "blackhole"):
        parameters = {
            n: parameter_experiments(harness, arch, n, f)
            for n, f in FAMILIES.items()
            if args.only in (None, n)
        }
        reconfigure = {
            n: reconfigure_experiments(harness, arch, n, FAMILIES[n])
            for n in RECONFIGURED_FAMILIES
            if args.only in (None, n)
        }
        residue = {
            t: residue_experiments(harness, arch, t)
            for t in trisc_build.THREADS
            if args.only is None
        }
        report[arch] = {
            "parameters": parameters,
            "reconfigure": reconfigure,
            "residue": residue,
        }
        print(
            arch,
            "operations",
            len(parameters),
            "rows",
            sum(len(r["rows"]) for r in parameters.values()),
            "reconfigure rows",
            sum(map(len, reconfigure.values())),
            "residue rows",
            sum(map(len, residue.values())),
            "base kernels with reports",
            [
                n
                for n, r in parameters.items()
                if r["base_reports"] or r["base_asserts"] or r["unmodelled"]
            ],
        )
    args.out.write_text(json.dumps(report, indent=1) + "\n")


if __name__ == "__main__":
    main()
