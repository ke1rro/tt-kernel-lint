#include "api/compute/common.h"
#include "api/compute/bcast.h"
#include "api/compute/reconfig_data_format.h"
#ifdef TRISC_MATH
#include "llk_math_transpose_dest.h"
#endif

void kernel_main() {
    compute_kernel_hw_startup(0, 0, 16);
    unary_bcast_init<BroadcastType::COL>(0);
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    tile_regs_acquire();
    unary_bcast<BroadcastType::COL>(0, 0, 0);
    MATH((_llk_math_transpose_dest_init_<true, false>()));
    MATH((_llk_math_transpose_dest_<true, false>(0)));
    reconfig_data_format(1, 1);
    unary_bcast_init<BroadcastType::COL>(1);
    unary_bcast<BroadcastType::COL>(1, 0, 1);
    tile_regs_commit();
    cb_pop_front(0, 1);
    cb_pop_front(1, 1);
}
