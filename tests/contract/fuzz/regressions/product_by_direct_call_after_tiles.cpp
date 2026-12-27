#include "api/compute/common.h"
#include "api/compute/matmul.h"
#include "api/compute/reconfig_data_format.h"

void kernel_main() {
    compute_kernel_hw_startup<SrcOrder::Reverse>(1, 0, 16);
    matmul_init(1, 0);
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    cb_wait_front(2, 1);
    tile_regs_acquire();
    matmul_tiles(1, 0, 0, 0, 0);
    reconfig_data_format(2, 1);
    UNPACK((llk_unpack_AB_matmul(1, 2, 0, 0)));
    MATH((llk_math_matmul<MATH_FIDELITY, MM_THROTTLE>(1)));
    tile_regs_commit();
    cb_pop_front(0, 1);
    cb_pop_front(1, 1);
    cb_pop_front(2, 1);
}
