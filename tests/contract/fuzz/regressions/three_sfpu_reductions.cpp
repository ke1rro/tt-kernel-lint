#include "api/compute/common.h"
#include "api/compute/compute_kernel_api.h"
#include "api/compute/pack.h"
#include "api/compute/reduce.h"
#include "api/compute/tile_move_copy.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 16);
    PACK((llk_pack_reduce_mask_config<ReduceDim::REDUCE_SCALAR, PackMode::Default>(16)));
    copy_init(0);
    cb_wait_front(0, 1);
    tile_regs_acquire();
    copy_tile(0, 0, 0);
    sfpu_reduce_init<PoolType::SUM, DataFormat::Float16_b>();
    sfpu_reduce<PoolType::SUM, DataFormat::Float16_b, ReduceDim::REDUCE_COL>(0);
    sfpu_reduce<PoolType::SUM, DataFormat::Float16_b, ReduceDim::REDUCE_ROW>(0);
    sfpu_reduce<PoolType::SUM, DataFormat::Float16_b, ReduceDim::REDUCE_COL>(0);
    tile_regs_commit();
    cb_pop_front(0, 1);
    tile_regs_wait();
    cb_reserve_back(16, 1);
    pack_tile(0, 16);
    cb_push_back(16, 1);
    tile_regs_release();
}
