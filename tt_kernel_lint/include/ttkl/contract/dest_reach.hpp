#pragma once

#include <vector>

#include "llvm/IR/Function.h"

#include "ttkl/contract/hook.hpp"
#include "ttkl/contract/state_access.hpp"

namespace tt::lint::contract {

/**
 * Replaces the kWindowBase hooks in `hooks` by a kWindowUse for the tiles that SFPU code reaches from there.
 *
 * The function that calls the reporter of a kWindowBase hook addresses the destination register relative to the tile
 * of the hook. An SFPU load or store in it whose address is `n` tiles further on uses that tile too. The address
 * counter only moves forward, so this is the first tile that the instruction can reach.
 *
 * Computes the tile numbers with new instructions in `function`, before the instruction that uses the tile.
 */
void AddReachedTiles(llvm::Function& function, const ThreadAccesses& accesses, std::vector<Hook>& hooks);

}  // namespace tt::lint::contract
