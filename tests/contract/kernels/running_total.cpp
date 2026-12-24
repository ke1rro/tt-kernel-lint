#include <cstdint>

#include "api/compute/common.h"
#include "api/compute/compute_kernel_hw_startup.h"
#include "api/compute/cumsum.h"
#include "api/compute/ema.h"
#include "api/compute/eltwise_unary/eltwise_unary.h"
#include "api/compute/mul_int_sfpu.h"
#include "api/compute/pack.h"
#include "api/compute/tile_move_copy.h"

void kernel_main() {
    constexpr auto kInput{tt::CBIndex::c_0};
    constexpr auto kOutput{tt::CBIndex::c_16};
    constexpr std::uint32_t kTiles{3};
    compute_kernel_hw_startup(kInput, kInput, kOutput);
    copy_init(kInput);
    for (std::uint32_t tile{0}; tile < kTiles; ++tile) {
        cb_wait_front(kInput, 1);
        tile_regs_acquire();
        copy_tile(kInput, 0, 0);
        cumsum_tile_init();
        cumsum_tile(0, tile == 0);
        mul_int_tile_init<DataFormat::Int32>();
        mul_int_tile<DataFormat::Int32>(2, 2, 2);
        tile_regs_commit();
        tile_regs_wait();
        cb_reserve_back(kOutput, 1);
        pack_tile(0, kOutput);
        cb_push_back(kOutput, 1);
        cb_pop_front(kInput, 1);
        tile_regs_release();
    }
}
