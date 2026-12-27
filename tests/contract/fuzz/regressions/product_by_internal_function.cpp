#include "api/compute/common.h"
#include "api/compute/matmul.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    matmul_init(1, 0);
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    tile_regs_acquire();
    UNPACK((llk_unpack_AB_matmul(1, 0, 0, 0)));
    MATH((_llk_math_matmul_<MATH_FIDELITY, MM_THROTTLE>(0)));
    tile_regs_commit();
    cb_pop_front(0, 1);
    cb_pop_front(1, 1);
}
