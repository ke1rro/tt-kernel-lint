#include <cstdint>

#include "api/compute/binary_comp.h"
#include "api/compute/common.h"
#include "api/compute/compute_kernel_api.h"
#include "api/compute/compute_kernel_hw_startup.h"
#include "api/compute/eltwise_binary_sfpu.h"
#include "api/compute/eltwise_unary/exp.h"
#include "api/compute/pack.h"
#include "api/compute/tile_move_copy.h"

namespace {

constexpr std::uint32_t kInput{0};
constexpr std::uint32_t kOutput{16};
constexpr std::uint32_t kUnitScale{0x3F800000};

}  // namespace

void kernel_main() {
    compute_kernel_hw_startup(kInput, kOutput);
    copy_init(kInput);
    cb_wait_front(kInput, 1);
    tile_regs_acquire();
    copy_tile(kInput, 0, 0);
    copy_tile(kInput, 0, 1);
    exp_tile_init<true, kUnitScale, InputClamping::None>();
    exp_tile<true, false, InputClamping::None>(0);
    add_binary_tile_init();
    add_binary_tile(1, 1, 1);
    tile_regs_commit();
    tile_regs_wait();
    cb_reserve_back(kOutput, 2);
    pack_tile(0, kOutput);
    pack_tile(1, kOutput);
    cb_push_back(kOutput, 2);
    tile_regs_release();
    cb_pop_front(kInput, 1);
}
