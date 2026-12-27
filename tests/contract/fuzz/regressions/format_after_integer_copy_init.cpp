#include "api/compute/common.h"
#include "api/compute/reconfig_data_format.h"
#include "api/compute/tile_move_copy.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 16);
    copy_init(0);
    MATH((llk_math_eltwise_unary_datacopy_init<DataCopyType::A2D, DST_ACCUM_MODE, BroadcastType::NONE, true>(0)));
    reconfig_data_format_srca(0, 2);
    cb_wait_front(2, 1);
    tile_regs_acquire();
    copy_tile(2, 0, 0);
    tile_regs_commit();
    cb_pop_front(2, 1);
}
