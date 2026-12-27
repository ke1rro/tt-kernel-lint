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
    tile_regs_acquire();
#ifdef ARCH_WORMHOLE
    MATH((_llk_math_fast_tilize_block_(0, unpack_dst_format[0], 2, 1)));
#else
    MATH((_llk_math_fast_tilize_block_<DST_ACCUM_MODE>(0, unpack_dst_format[0], 4)));
#endif
    tile_regs_commit();
    cb_pop_front(0, 2);
    fast_tilize_uninit(0, 16, 2);
}
