#pragma once

#include <cstdint>
#include <vector>

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/IR/Function.h"

#include "ttkl/contract/hook.hpp"
#include "ttkl/contract/state_access.hpp"

namespace tt::lint::contract {

/** Shared registers that `access` can touch. They are all of its space when it does not determine the address. */
[[nodiscard]] RegisterSet SharedRegistersOf(const HardwareEffect& access);

/** Relation between the accesses of a thread and its operation scopes. */
struct ScopedAccesses {
    /** Owner of the outermost scope around each access that has one. */
    llvm::DenseMap<const llvm::Instruction*, std::uint32_t> owners;
    /** Reads of shared registers outside every scope. */
    std::vector<const StateAccess*> unscoped_reads;
    /** Shared registers that an instruction outside every scope may load, replayed instructions included. */
    llvm::MapVector<const llvm::Instruction*, RegisterSet> unscoped_writes;
    /** Hooks of functions without a contract for which a scope states the owner of what they load. */
    llvm::DenseSet<const llvm::Instruction*> scoped_undescribed;
};

/**
 * Fills in the registers of every operation scope from what its inlined function does.
 *
 * A scope uses a register when it may read it before it loads it, and it loads what it writes. A read or a write that
 * does not happen on every path through the scope counts as possible. Reads by recorded instructions and by
 * macro-operation templates belong to the scope that runs them, if a scope of the same owner recorded them. The same
 * holds for what they load. Scopes inside another scope are removed from `hooks`.
 *
 * @param accesses Accesses of `function`, which must outlive the result.
 */
[[nodiscard]] ScopedAccesses ResolveOperationScopes(
    llvm::Function& function, std::vector<Hook>& hooks, const ThreadAccesses& accesses, Architecture architecture);

}  // namespace tt::lint::contract
