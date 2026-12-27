#include "api/compute/common.h"
#include "api/compute/eltwise_binary.h"
#include "api/compute/reconfig_data_format.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    add_init(0, 1);
    MATH((llk_math_reconfig_data_format_srca<DST_ACCUM_MODE, false>(0, 2)));
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    tile_regs_acquire();
    add_tiles(0, 1, 0, 0, 0);
    tile_regs_commit();
    cb_pop_front(0, 1);
    cb_pop_front(1, 1);
}
