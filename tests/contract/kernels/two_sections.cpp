#include <cstdint>

#include "api/compute/common.h"
#include "api/compute/compute_kernel_api.h"
#include "api/compute/compute_kernel_hw_startup.h"
#include "api/compute/pack.h"
#include "api/compute/tile_move_copy.h"

void kernel_main() {
    constexpr std::uint32_t kFirst{0};
    constexpr std::uint32_t kSecond{1};
    constexpr std::uint32_t kOutput{16};

    compute_kernel_hw_startup(kFirst, kSecond, kOutput);
    copy_init(kFirst);
    cb_wait_front(kFirst, 1);
    cb_wait_front(kSecond, 1);
    cb_reserve_back(kOutput, 2);

    tile_regs_acquire();
    copy_tile(kFirst, 0, 0);
    tile_regs_commit();
    tile_regs_wait();
    pack_tile(0, kOutput);
    tile_regs_release();

    tile_regs_acquire();
    copy_tile(kSecond, 0, 0);
    tile_regs_commit();
    tile_regs_wait();
    pack_tile(0, kOutput);
    tile_regs_release();

    cb_push_back(kOutput, 2);
    cb_pop_front(kFirst, 1);
    cb_pop_front(kSecond, 1);
}
