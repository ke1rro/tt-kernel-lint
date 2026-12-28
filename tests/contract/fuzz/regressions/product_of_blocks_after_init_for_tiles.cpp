#include "api/compute/common.h"
#include "api/compute/matmul.h"

void kernel_main() {
    compute_kernel_hw_startup<SrcOrder::Reverse>(1, 2, 16);
    matmul_init(1, 2);
    cb_wait_front(2, 1);
    cb_wait_front(1, 1);
    tile_regs_acquire();
    matmul_block(1, 2, 0, 0, 0, 0, 1, 1, 1);
    tile_regs_commit();
    cb_pop_front(2, 1);
    cb_pop_front(1, 1);
}
