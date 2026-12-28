#include <cstdint>

#include "api/compute/common.h"
#include "api/compute/compute_kernel_api.h"
#include "api/compute/compute_kernel_hw_startup.h"
#include "api/compute/pack.h"
#include "api/compute/reconfig_data_format.h"
#include "api/compute/tile_move_copy.h"

void kernel_main() {
    constexpr std::uint32_t kInput{0};
    constexpr std::uint32_t kSameFormat{1};
    constexpr std::uint32_t kOutput{16};

    compute_kernel_hw_startup(kInput, kSameFormat, kOutput);
    reconfig_data_format_srca(kInput);
    copy_init(kInput);

    cb_wait_front(kInput, 1);
    cb_reserve_back(kOutput, 1);
    tile_regs_acquire();
    copy_tile(kInput, 0, 0);
    signbit_tile_init();
    signbit_tile(0);
    tile_regs_commit();
    tile_regs_wait();
    pack_tile(0, kOutput);
    tile_regs_release();
    cb_push_back(kOutput, 1);
    cb_pop_front(kInput, 1);
}
