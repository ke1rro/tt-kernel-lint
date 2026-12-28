#include "api/compute/common.h"
#include "api/compute/tile_move_copy.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 16);
    copy_init(0);
    cb_wait_front(0, 1);
    tile_regs_acquire();
    UNPACK((llk_unpack_A<BroadcastType::NONE, false, EltwiseBinaryReuseDestType::NONE, UnpackToDestEn>(0, 0)));
    MATH((_llk_math_eltwise_unary_datacopy_<DataCopyType::A2D, DST_SYNC_MODE, DST_ACCUM_MODE, BroadcastType::NONE>(0, unpack_src_format[0], unpack_dst_format[0])));
    tile_regs_commit();
    cb_pop_front(0, 1);
}
