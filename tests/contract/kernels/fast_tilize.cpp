#include <cstdint>

#include "api/compute/common.h"
#include "api/compute/compute_kernel_hw_startup.h"
#include "api/compute/pack.h"
#include "api/compute/tile_move_copy.h"
#include "api/compute/tilize.h"

namespace {

constexpr std::uint32_t kInput{0};
constexpr std::uint32_t kOutput{16};
constexpr std::uint32_t kWidth{2};

}  // namespace

void kernel_main() {
    compute_kernel_hw_startup(kInput, kOutput);
    cb_wait_front(kInput, kWidth);
    fast_tilize_init(kInput, kWidth, kOutput);
    cb_reserve_back(kOutput, kWidth);
    fast_tilize_block(kInput, kWidth, kOutput);
    cb_push_back(kOutput, kWidth);
    fast_tilize_uninit(kInput, kOutput, kWidth);

    copy_init(kInput);
    tile_regs_acquire();
    copy_tile(kInput, 0, 0);
    tile_regs_commit();
    tile_regs_wait();
    cb_reserve_back(kOutput, 1);
    pack_tile(0, kOutput);
    cb_push_back(kOutput, 1);
    tile_regs_release();
    cb_pop_front(kInput, kWidth);
}
