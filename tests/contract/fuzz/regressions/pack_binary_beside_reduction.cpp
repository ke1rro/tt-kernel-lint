#include "api/compute/common.h"
#include "api/compute/eltwise_binary_sfpu.h"
#include "api/compute/eltwise_unary/fill.h"
#include "api/compute/pack.h"
#include "api/compute/reduce.h"
// Dst 3 = Dst 1 + Dst 2 is an ordinary tile. It is packed under the edge masks of the reduction, which keep one datum.
void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    reduce_init<PoolType::SUM, ReduceDim::REDUCE_SCALAR>(0, 1, 16);
    cb_wait_front(0, 1);
    cb_wait_front(1, 1);
    cb_reserve_back(16, 2);
    tile_regs_acquire();
    reduce_tile<PoolType::SUM, ReduceDim::REDUCE_SCALAR>(0, 1, 0, 0, 0);
    fill_tile_init();
    fill_tile(1, 2.0f);
    fill_tile(2, 2.0f);
    add_binary_tile_init();
    add_binary_tile(1, 2, 3);
    tile_regs_commit();
    tile_regs_wait();
    pack_tile(0, 16);
    pack_tile(3, 16);
    tile_regs_release();
    reduce_uninit();
    cb_push_back(16, 2);
    cb_pop_front(0, 1);
    cb_pop_front(1, 1);
}
