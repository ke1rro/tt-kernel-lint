#include "api/compute/common.h"
#include "api/compute/eltwise_binary.h"
#include "api/compute/matmul.h"
#include "api/compute/reduce.h"
#include "api/compute/bcast.h"
#include "api/compute/tile_move_copy.h"
#include "api/compute/tilize.h"
#include "api/compute/pack_untilize.h"
#include "api/compute/transpose.h"
#include "api/compute/reconfig_data_format.h"
#include "api/compute/pack.h"
#include "api/compute/eltwise_unary/eltwise_unary.h"
#include "api/compute/eltwise_unary/exp.h"
#include "api/compute/eltwise_unary/negative.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    fast_tilize_init(0, 2, 16);
    cb_wait_front(0, 2);
    cb_reserve_back(16, 2);
    fast_tilize_block(0, 2, 16);
    cb_push_back(16, 2);
    cb_pop_front(0, 2);
    UNPACK((llk_unpack_fast_tilize_uninit<DST_ACCUM_MODE>()));
    MATH((llk_math_fast_tilize_uninit<false>(0)));
    PACK((llk_pack_fast_tilize_uninit<DST_ACCUM_MODE>(16)));
    add_init(0, 1);
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    tile_regs_acquire();
    add_tiles(0, 1, 0, 0, 0);
    tile_regs_commit();
    tile_regs_wait();
    cb_reserve_back(16, 1);
    pack_tile(0, 16);
    cb_push_back(16, 1);
    tile_regs_release();
    cb_pop_front(0, 1);
    cb_pop_front(1, 1);
}
