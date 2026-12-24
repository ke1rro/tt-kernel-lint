"""Kernels that keep one operation initialized while another one runs.

Every NAME_once kernel has a NAME_each partner that initializes each operation right
before it runs. The partner is the reference: a kernel is wrong on a device if its
output differs from the output of the partner.

LABELS holds for Wormhole and BLACKHOLE_LABELS replaces entries of it for Blackhole.

The Blackhole labels are the outputs of a p150b card, in card-join.json of
docs/research/unified-verification/results/P-registers. The matmul_*_once kernels may
hang a device and did not run on the card. Their Blackhole labels come from the
simulator, which ran them correctly with SFPLOADMACRO disabled.

The labels of the add_max_* kernels on Blackhole are outputs of the same card, in
docs/development/production-readiness/evidence/sfploadmacro-templates-blackhole.json.
exp_fast replaces the SFPLOADMACRO templates of max there, and the first tile differs
even between runs. The simulator cannot run SFPLOADMACRO.

The Wormhole labels agree with the simulator except for add_cumsum_exp_fast_once, which
that simulator also ran correctly without SFPLOADMACRO. Its label is derived from the
contracts and matches the card. No Wormhole silicon was available.
"""

INCLUDES = "\n".join(
    f'#include "api/compute/{name}.h"'
    for name in (
        "matmul",
        "eltwise_unary/exp",
        "eltwise_unary/recip",
        "eltwise_unary/relu",
        "eltwise_unary/eltwise_unary",
        "eltwise_unary/negative",
        "eltwise_unary/rand",
        "cumsum",
        "binary_max_min",
    )
)
OPERATIONS = {
    "add": ("add_init(cb_in0, cb_in1);", "add_tiles(cb_in0, cb_in1, 0, 0, 0);"),
    "matmul": (
        "matmul_init(cb_in0, cb_in1);",
        "matmul_tiles(cb_in0, cb_in1, 0, 0, 0);",
    ),
    "exp": ("exp_tile_init();", "exp_tile(0);"),
    "exp_fast": (
        "exp_tile_init<true, 0x3F800000, InputClamping::None>();",
        "exp_tile<true, false, InputClamping::None>(0);",
    ),
    "exp_fast_init": (
        "exp_tile_init<true, 0x3F800000, InputClamping::None>();",
        "",
    ),
    "cumsum": ("cumsum_tile_init();", "cumsum_tile(0);"),
    "recip": ("recip_tile_init();", "recip_tile(0);"),
    "negative": ("negative_tile_init();", "negative_tile(0);"),
    "relu_max": ("relu_max_tile_init();", "relu_max_tile(0, 0x40a00000);"),
    "max": ("binary_max_tile_init();", "binary_max_tile(0, 0, 0);"),
    "rand": ("rand_tile_init(7);", "rand_tile(1, 0, 0x3f800000);"),
}
PROGRAMS = {
    "add_exp": ("add", "exp"),
    "add_negative_exp": ("add", "negative", "exp"),
    "add_exp_recip": ("add", "exp", "recip"),
    "add_recip_exp": ("add", "recip", "exp"),
    "add_relu_max_exp": ("add", "relu_max", "exp"),
    "add_rand_exp": ("add", "rand", "exp"),
    "add_cumsum": ("add", "cumsum"),
    "add_cumsum_exp_fast": ("add", "cumsum", "exp_fast"),
    "add_max_negative": ("add", "max", "negative"),
    "add_max_exp_fast": ("add", "max", "exp_fast"),
    "add_exp_exp_fast_init": ("add", "exp", "exp_fast_init"),
    "matmul_exp": ("matmul", "exp"),
    "matmul_recip": ("matmul", "recip"),
    "matmul_rand": ("matmul", "rand"),
}
LABELS = {
    "add_exp_recip_once": {"math": "violated"},
    "add_recip_exp_once": {"math": "violated"},
    "add_rand_exp_once": {"math": "violated"},
    "matmul_exp_once": {"math": "violated"},
    "add_cumsum_exp_fast_once": {"math": "violated"},
    "add_max_exp_fast_once": {"math": "violated"},
    "add_exp_exp_fast_init_once": {"math": "violated"},
}
BLACKHOLE_LABELS = {
    "add_recip_exp_once": {},
    "add_rand_exp_once": {},
    "matmul_exp_once": {},
    "add_relu_max_exp_once": {"math": "violated"},
}
TILES = 3


def cases(source):
    start = source.index("    add_init(cb_in0, cb_in1);")
    head = source[:start].replace(
        '#include "api/compute/common.h"',
        f'#include "api/compute/common.h"\n{INCLUDES}',
        1,
    )
    for name, operations in PROGRAMS.items():
        for mode in ("once", "each"):
            before = "\n    ".join(
                OPERATIONS[operation][0] for operation in operations if mode == "once"
            )
            body = "\n        ".join(
                line
                for operation in operations
                for line in OPERATIONS[operation][mode == "once" :]
            )
            yield f"{name}_{mode}", f"""{head}    {before}
    for (uint32_t tile = 0; tile < {TILES}; ++tile) {{
        cb_wait_front(cb_in0, 1);
        cb_wait_front(cb_in1, 1);
        tile_regs_acquire();
        {body}
        tile_regs_commit();
        tile_regs_wait();
        cb_reserve_back(cb_out0, 1);
        pack_tile(0, cb_out0);
        cb_push_back(cb_out0, 1);
        cb_pop_front(cb_in0, 1);
        cb_pop_front(cb_in1, 1);
        tile_regs_release();
    }}
}}
"""
