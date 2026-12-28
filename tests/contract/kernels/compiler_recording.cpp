#include <cstdint>

#include "api/compute/common.h"
#include "api/compute/compute_kernel_hw_startup.h"
#include "api/compute/eltwise_unary/sqrt.h"
#include "api/compute/matmul.h"
#include "api/compute/pack.h"

namespace {

constexpr auto kLeft{tt::CBIndex::c_0};
constexpr auto kRight{tt::CBIndex::c_1};
constexpr auto kOutput{tt::CBIndex::c_16};

[[gnu::noinline]] void Setup() { matmul_init(kLeft, kRight); }

void Multiply() {
    tile_regs_acquire();
    matmul_tiles(kLeft, kRight, 0, 0, 0);
    tile_regs_commit();
    tile_regs_wait();
    cb_reserve_back(kOutput, 1);
    pack_tile(0, kOutput);
    cb_push_back(kOutput, 1);
    tile_regs_release();
}

}  // namespace

void kernel_main() {
    compute_kernel_hw_startup<SrcOrder::Reverse>(kLeft, kRight, kOutput);
    Setup();
    sqrt_tile_init();
    cb_wait_front(kLeft, 1);
    cb_wait_front(kRight, 1);
    Multiply();
    tile_regs_acquire();
    sqrt_tile(0);
    tile_regs_commit();
    tile_regs_wait();
    tile_regs_release();
    Multiply();
    cb_pop_front(kLeft, 1);
    cb_pop_front(kRight, 1);
}
