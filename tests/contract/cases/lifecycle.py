"""Kernels that omit, replace or reorder the initialization of an operation.

A thread is labelled "violated" when some feasible path breaks a hardware requirement.
Two differences from the LLK documentation follow from that: `wrong` and similar cases
leave the unpack thread clean, because the unpack programs for addition and
multiplication are the same, and `callback*` is clean, because `reduce_uninit` does not
depend on the operation that is set up when it runs.
"""

_NOT_INITIALIZED = {"unpack": "violated", "math": "violated"}
_WRONG_MATH = {"math": "violated"}

LABELS = {
    "base": {},
    "omit": _NOT_INITIALIZED,
    "wrong": _WRONG_MATH,
    "destructor": _WRONG_MATH,
    "direct": _WRONG_MATH,
    "dialect": _NOT_INITIALIZED,
    "no_wait": {"unpack": "violated"},
    "no_release": {"pack": "violated"},
    "indirect": _WRONG_MATH,
    "same": {},
    "sametrue": {},
    "samefalse": {},
    "inverted": _WRONG_MATH,
    "invertedtrue": _WRONG_MATH,
    "invertedfalse": _WRONG_MATH,
    "rowROWmath": {},
    "rowROWunpack": {},
    "rowCOLmath": _NOT_INITIALIZED,
    "rowCOLunpack": _NOT_INITIALIZED,
    "rawROWmath": {},
    "rawROWunpack": {},
    "rawCOLmath": _NOT_INITIALIZED,
    "rawCOLunpack": _NOT_INITIALIZED,
    "loop1": {},
    "expanded1": {},
    "loop2": _WRONG_MATH,
    "expanded2": _WRONG_MATH,
    "ema_clear_previous_output": {},
    "ema_tile": _WRONG_MATH,
    "singlemath": {},
    "singleunpack": {},
    "callbackmath": {},
    "callbackunpack": {},
}


def cases(source):
    init = "add_init(cb_in0, cb_in1);"
    mul = "mul_init(cb_in0, cb_in1);"
    choice = "static volatile bool input; const bool b=input;"
    yield "base", source
    yield "omit", source.replace(init, "")
    yield "wrong", source.replace(init, mul)
    yield "destructor", source.replace(
        init, init + " { struct X { ~X(){ mul_init(0,1); } }; X x; }"
    )
    yield "direct", source.replace(
        init,
        init + " MATH((llk_math_eltwise_binary_init<EltwiseBinaryType::ELWMUL,"
        " BroadcastType::NONE, MATH_FIDELITY>(cb_in0,cb_in1,true)));",
    )
    yield "dialect", source.replace(
        init, "\n#if __cplusplus >= 202002L\n" + init + "\n#endif\n"
    )
    yield "no_wait", source.replace("cb_wait_front(cb_in1, 1);", "")
    yield "no_release", source.replace("tile_regs_release();", "")
    yield "indirect", source.replace(
        init, choice + " auto fn=b ? &add_init : &mul_init; fn(0,1,false,0);"
    )
    for name, pred in (("same", "b"), ("inverted", "!b")):
        pair = source.replace(init, choice + " if(b) " + init + " else " + mul).replace(
            "add_tiles(",
            f"if({pred}) add_tiles(cb_in0,cb_in1,0,0,dst_reg); else mul_tiles(",
        )
        yield name, pair
        for value in ("true", "false"):
            yield name + value, pair.replace(choice, f"constexpr bool b={value};")
    use = "add_tiles(cb_in0, cb_in1, 0, 0, dst_reg);"
    broadcast = '#include "api/compute/bcast.h"\n' + source
    direct_row = (
        "MATH((llk_math_eltwise_binary_init<EltwiseBinaryType::ELWADD,"
        " BroadcastType::ROW, MathFidelity::LoFi>(0,1,false)));"
        " UNPACK((llk_unpack_AB_init<BroadcastType::ROW>(0,1)));"
    )
    for name, setup in (("row", "add_bcast_rows_init(0,1);"), ("raw", direct_row)):
        for dim in ("ROW", "COL"):
            op = f"add_tiles_bcast<BroadcastType::{dim}>(0,1,0,0,0);"
            for role in ("math", "unpack"):
                yield name + dim + role, broadcast.replace(init, setup).replace(use, op)
    for count in (1, 2):
        body = use + mul
        yield f"loop{count}", source.replace(
            use, f"for(unsigned i=0;i<{count};++i){{{body}}}"
        )
        yield f"expanded{count}", source.replace(use, body * count)
    for op in ("ema_clear_previous_output", "ema_tile"):
        args = "" if op.endswith("output") else "0"
        yield op, '#include "api/compute/ema.h"\n' + source.replace(
            init, f"ema_init(0,0); {op}({args}); " + init
        )
    reduce = '#include "api/compute/reduce.h"\n' + source.replace(
        init, "reduce_init<PoolType::MAX,ReduceDim::REDUCE_ROW>(0,1,16);"
    )
    tile = "reduce_tile<PoolType::MAX,ReduceDim::REDUCE_ROW>(0,1,0,0,0);"
    for name, copy in (("single", ""), ("callback", "copy_init(0); copy_tile(0,0,1);")):
        for role in ("math", "unpack"):
            yield name + role, reduce.replace(use, tile + copy + "reduce_uninit(0);")
