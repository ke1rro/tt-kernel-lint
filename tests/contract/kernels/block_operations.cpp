#include <cstdint>

#include "api/compute/common.h"
#include "api/compute/compute_kernel_hw_startup.h"
#include "api/compute/eltwise_binary_sfpu.h"
#include "api/compute/matmul.h"
#include "api/compute/pack.h"
#include "api/compute/tilize.h"

namespace {

constexpr std::uint32_t kInput{0};
constexpr std::uint32_t kFactor{1};
constexpr std::uint32_t kOutput{16};
constexpr std::uint32_t kSide{2};
constexpr std::uint32_t kTiles{kSide * kSide};
constexpr std::uint32_t kTilizedTiles{4};

}  // namespace

void kernel_main() {
    compute_kernel_hw_startup<SrcOrder::Reverse>(kInput, kFactor, kOutput);
    cb_wait_front(kInput, kTiles);
    cb_wait_front(kFactor, kTiles);
    cb_reserve_back(kOutput, kTiles);
    matmul_block_init(kInput, kFactor, 0, kSide, kSide, kSide);
    tile_regs_acquire();
    matmul_block(kInput, kFactor, 0, 0, 0, 0, kSide, kSide, kSide);
    add_binary_tile_init();
    add_binary_tile(0, 1, 0);
    tile_regs_commit();
    tile_regs_wait();
    for (std::uint32_t tile{0}; tile < kTiles; ++tile) {
        pack_tile(tile, kOutput);
    }
    tile_regs_release();
    cb_push_back(kOutput, kTiles);
    cb_pop_front(kInput, kTiles);
    cb_pop_front(kFactor, kTiles);

    cb_wait_front(kInput, kTilizedTiles);
    cb_reserve_back(kOutput, kTilizedTiles);
    tilize_init(kInput, kTilizedTiles, kOutput);
    tilize_block(kInput, kTilizedTiles, kOutput);
    tilize_uninit(kInput, kOutput);
    cb_push_back(kOutput, kTilizedTiles);
    cb_pop_front(kInput, kTilizedTiles);
}
