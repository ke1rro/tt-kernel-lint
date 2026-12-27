#include "api/compute/common.h"
#include "api/compute/matmul.h"

void kernel_main() {
    compute_kernel_hw_startup<SrcOrder::Reverse>(1, 2, 16);
    matmul_block_init(1, 2);
    cb_wait_front(2, 1);
    cb_wait_front(1, 1);
    tile_regs_acquire();
    UNPACK((llk_unpack_AB_matmul(1, 2, 0, 0)));
    MATH((llk_math_matmul<MathFidelity::LoFi, MM_THROTTLE>(0)));
    tile_regs_commit();
    cb_pop_front(2, 1);
    cb_pop_front(1, 1);
}
