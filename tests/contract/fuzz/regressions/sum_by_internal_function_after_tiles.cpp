#include "api/compute/common.h"
#include "api/compute/eltwise_binary.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    add_init(0, 1);
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    tile_regs_acquire();
    add_tiles(0, 1, 0, 0, 0);
    UNPACK((llk_unpack_AB(0, 1, 0, 0)));
    MATH((_llk_math_eltwise_binary_<EltwiseBinaryType::ELWADD, BroadcastType::NONE, DST_SYNC_MODE, DST_ACCUM_MODE, MathFidelity::LoFi>(ckernel::DEFAULT_TENSOR_SHAPE, 1, true)));
    tile_regs_commit();
    cb_pop_front(0, 1);
    cb_pop_front(1, 1);
}
