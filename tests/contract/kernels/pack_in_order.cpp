#include <cstdint>

#include "api/compute/common.h"
#include "api/compute/compute_kernel_hw_startup.h"
#include "api/compute/pack.h"
#include "api/compute/tile_move_copy.h"

namespace {

constexpr std::uint32_t kInput{0};
constexpr std::uint32_t kOutput{16};
constexpr std::uint32_t kTiles{2};
constexpr std::uint32_t kReserved{2};
constexpr std::uint32_t kBlocks{3};

}  // namespace

void kernel_main() {
    compute_kernel_hw_startup(kInput, kOutput);
    copy_init(kInput);
    for (std::uint32_t block{0}; block < kBlocks; ++block) {
        cb_wait_front(kInput, kTiles);
        tile_regs_acquire();
        for (std::uint32_t tile{0}; tile < kTiles; ++tile) {
            copy_tile(kInput, tile, tile);
        }
        tile_regs_commit();
        tile_regs_wait();
        cb_reserve_back(kOutput, kReserved);
        for (std::uint32_t tile{0}; tile < kTiles; ++tile) {
            pack_tile(tile, kOutput);
        }
        cb_push_back(kOutput, kReserved);
        tile_regs_release();
        cb_pop_front(kInput, kTiles);
    }
}
