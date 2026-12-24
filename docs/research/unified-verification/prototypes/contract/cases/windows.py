"""Kernel variants for the window contracts. LABELS gives the expected verdict per
thread, from the hardware protocol."""

ACQUIRE = "tile_regs_acquire();"
COMMIT = "tile_regs_commit();"
WAIT = "tile_regs_wait();"
RELEASE = "tile_regs_release();"
USE = "add_tiles(cb_in0, cb_in1, 0, 0, dst_reg);"
PACK = "pack_tile(dst_reg, cb_out0);"
RUNTIME = "const uint32_t n = get_arg_val<uint32_t>(0); "

LABELS = {
    "base": {},
    "no_acquire": {"math": "violated"},
    "no_commit": {"math": "violated"},
    "no_regs_wait": {"pack": "violated"},
    "no_release": {"pack": "violated"},
    "no_cb_wait": {"unpack": "violated"},
    "wrong_cb_wait": {"unpack": "violated"},
    "no_reserve": {"pack": "violated"},
    "pop_too_many": {"unpack": "violated"},
    "push_too_many": {"pack": "violated"},
    "dst_index_7": {},
    "dst_index_8": {"math": "violated"},
    "dst_loop_8": {},
    "dst_loop_9": {"math": "violated"},
    "cb_index_past_wait": {"unpack": "violated"},
    "block_runtime": {},
    "block_runtime_off_by_one": {"unpack": "violated"},
    "loop_runtime": {},
    "correlated_wait": {},
    "anticorrelated_wait": {"unpack": "violated"},
    "split_wait": {},
    "alternating_cb": {},
    "alternating_cb_swapped": {"unpack": "violated"},
    "table_excludes_branch": {},
}

RUNS = {
    "loop_runtime": {"outputs": 2},
    "anticorrelated_wait": {"arguments": [2, 0]},
}


def cases(source):
    waits = "cb_wait_front(cb_in0, 1);", "cb_wait_front(cb_in1, 1);"
    pops = "cb_pop_front(cb_in0, 1);", "cb_pop_front(cb_in1, 1);"
    for text in (
        ACQUIRE,
        COMMIT,
        WAIT,
        RELEASE,
        USE,
        *waits,
        *pops,
        "cb_reserve_back(cb_out0, 1);",
    ):
        if source.count(text) != 1:
            raise ValueError(f"unexpected fixture: {text}")

    def block(count, index="i"):
        return (
            source.replace(waits[0], f"cb_wait_front(cb_in0, {count});")
            .replace(waits[1], f"cb_wait_front(cb_in1, {count});")
            .replace(pops[0], f"cb_pop_front(cb_in0, {count});")
            .replace(pops[1], f"cb_pop_front(cb_in1, {count});")
            .replace(
                USE,
                f"for (uint32_t i = 0; i < {count}; ++i) "
                f"{{ add_tiles(cb_in0, cb_in1, {index}, i, 0); }}",
            )
        )

    def runtime(text):
        return text.replace("cb_wait_front(cb_in0", RUNTIME + "cb_wait_front(cb_in0", 1)

    def dst(expression, count=None):
        call = f"add_tiles(cb_in0, cb_in1, 0, 0, {expression});"
        return source.replace(
            USE,
            (
                call
                if count is None
                else f"for (uint32_t i = 0; i < {count}; ++i) {{ {call} }}"
            ),
        )

    def alternating(waited, popped):
        choice = "i % 2 == {} ? cb_in0 : cb_in1"
        return source.replace(
            pops[1],
            f"{pops[1]} {RUNTIME}for (uint32_t i = 0; i < n; ++i) "
            f"{{ cb_wait_front({choice.format(waited)}, 1); "
            f"cb_pop_front({choice.format(popped)}, 1); }}",
        )

    variants = {
        "base": source,
        "no_acquire": source.replace(ACQUIRE, ""),
        "no_commit": source.replace(COMMIT, ""),
        "no_regs_wait": source.replace(WAIT, ""),
        "no_release": source.replace(RELEASE, ""),
        "no_cb_wait": source.replace(waits[1], ""),
        "wrong_cb_wait": source.replace(waits[1], waits[0]),
        "no_reserve": source.replace("cb_reserve_back(cb_out0, 1);", ""),
        "pop_too_many": source.replace(pops[1], "cb_pop_front(cb_in1, 2);"),
        "push_too_many": source.replace(
            "cb_push_back(cb_out0, 1);", "cb_push_back(cb_out0, 2);"
        ),
        "dst_index_7": dst("7"),
        "dst_index_8": dst("8"),
        "dst_loop_8": dst("i", 8),
        "dst_loop_9": dst("i", 9),
        "cb_index_past_wait": source.replace(
            USE, "add_tiles(cb_in0, cb_in1, 0, 1, 0);"
        ),
        "block_runtime": runtime(block("n")),
        "block_runtime_off_by_one": runtime(block("n", "i + 1")),
        "loop_runtime": source.replace(
            waits[0], RUNTIME + "for (uint32_t j = 0; j < n; ++j) { " + waits[0]
        ).replace(RELEASE, RELEASE + " }"),
        "correlated_wait": source.replace(
            waits[1], "const bool b = get_arg_val<uint32_t>(1) != 0; if (b) " + waits[1]
        )
        .replace(USE, "if (b) " + USE)
        .replace(pops[1], "if (b) " + pops[1]),
        "anticorrelated_wait": source.replace(
            waits[1], "const bool b = get_arg_val<uint32_t>(1) != 0; if (b) " + waits[1]
        )
        .replace(USE, "if (!b) " + USE)
        .replace(pops[1], "if (b) " + pops[1]),
        "split_wait": source.replace(waits[1], waits[1] + " cb_wait_front(cb_in1, 2);")
        .replace(USE, "add_tiles(cb_in0, cb_in1, 0, 1, 0);")
        .replace(pops[1], pops[1] + " " + pops[1]),
        "alternating_cb": alternating(0, 0),
        "alternating_cb_swapped": alternating(0, 1),
        "table_excludes_branch": source.replace(
            waits[0],
            f"{RUNTIME}static constexpr uint32_t kFaces[] = {{16, 8, 4, 16}}; "
            f"{waits[0]} if (kFaces[n & 3] == 2) {{ cb_pop_front(cb_in0, 3); }}",
        ),
    }
    if variants.keys() != LABELS.keys():
        raise ValueError("labels and variants differ")
    yield from variants.items()
