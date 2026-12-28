#include "api/compute/common.h"
#include "api/compute/compute_kernel_hw_startup.h"
#include "api/compute/eltwise_unary/polygamma.h"
#include "api/compute/pack.h"
#include "api/compute/tile_move_copy.h"

void kernel_main() {
    constexpr auto kInput{tt::CBIndex::c_0};
    constexpr auto kOutput{tt::CBIndex::c_16};
    compute_kernel_hw_startup(kInput, kInput, kOutput);
    copy_init(kInput);
    polygamma_tile_init();
    cb_wait_front(kInput, 1);
    tile_regs_acquire();
    copy_tile(kInput, 0, 0);
    polygamma_tile(0, 0x3f800000, 0x3f800000);
    tile_regs_commit();
    tile_regs_wait();
    cb_reserve_back(kOutput, 1);
    pack_tile(0, kOutput);
    cb_push_back(kOutput, 1);
    cb_pop_front(kInput, 1);
    tile_regs_release();
}
