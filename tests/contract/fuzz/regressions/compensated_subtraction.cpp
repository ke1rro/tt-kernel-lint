#include "api/compute/common.h"
#include "api/compute/experimental/layernorm.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    sub_bcast_cols_compensated_init(0, 1);
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    tile_regs_acquire();
    sub_bcast_cols_compensated(0, 1, 0, 0, 1);
    tile_regs_commit();
    cb_pop_front(0, 1);
    cb_pop_front(1, 1);
}
