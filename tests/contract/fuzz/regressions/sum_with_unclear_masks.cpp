#include "api/compute/common.h"
#include "api/compute/compute_kernel_api.h"
#include "api/compute/eltwise_binary_sfpu.h"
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
    copy_tile(0, 0, 1);
    sfpu_reduce_init<PoolType::SUM, DataFormat::Float16_b>();
    sfpu_reduce<PoolType::SUM, DataFormat::Float16_b, ReduceDim::REDUCE_COL>(0);
    sfpu_reduce<PoolType::SUM, DataFormat::Float16_b, ReduceDim::REDUCE_ROW>(0);
    sfpu_reduce<PoolType::SUM, DataFormat::Float16_b, ReduceDim::REDUCE_COL>(1);
    add_binary_tile_init();
    add_binary_tile(0, 1, 2);
    add_binary_tile(0, 1, 3);
    sfpu_reduce_init<PoolType::SUM, DataFormat::Float16_b>();
    sfpu_reduce<PoolType::SUM, DataFormat::Float16_b, ReduceDim::REDUCE_COL>(3);
    tile_regs_commit();
    cb_pop_front(0, 1);
    tile_regs_wait();
    cb_reserve_back(16, 2);
    pack_tile(2, 16);
    pack_tile(3, 16);
    cb_push_back(16, 2);
    tile_regs_release();
}
