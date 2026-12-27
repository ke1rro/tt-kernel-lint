#include "api/compute/common.h"
#include "api/compute/tile_move_copy.h"

void kernel_main() {
    compute_kernel_hw_startup(2, 16);
    UNPACK((llk_unpack_reconfig_data_format_srca<
            DST_ACCUM_MODE,
            p_dim_stride_target::IGNORE,
            false>(0)));
    copy_init(0);
    cb_wait_front(0, 1);
    tile_regs_acquire();
    copy_tile(0, 0, 0);
    tile_regs_commit();
    cb_pop_front(0, 1);
}
