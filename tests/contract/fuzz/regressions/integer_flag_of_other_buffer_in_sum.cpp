#include "api/compute/common.h"
#include "api/compute/eltwise_binary.h"
#include "api/compute/reconfig_data_format.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    reconfig_data_format_skip_int8(2, 1);
    add_init(2, 1);
    cb_wait_front(2, 1);
    cb_wait_front(1, 1);
    tile_regs_acquire();
    UNPACK((llk_unpack_AB(2, 1, 0, 0)));
    MATH((llk_math_eltwise_binary<EltwiseBinaryType::ELWADD, BroadcastType::NONE, DST_ACCUM_MODE, MathFidelity::LoFi>(0)));
    tile_regs_commit();
    cb_pop_front(2, 1);
    cb_pop_front(1, 1);
}
