#pragma once

#include <cstdint>
#include <vector>

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SetVector.h"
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
    /**
     * Instructions outside every scope that read shared registers. A read of an SFPU data register counts only if the
     * register may have been loaded before the last scope.
     */
    llvm::SetVector<const llvm::Instruction*> unscoped_reads;
    /** Shared registers that an instruction outside every scope may load, if a scope reads them. */
    llvm::MapVector<const llvm::Instruction*, RegisterSet> unscoped_writes;
    /**
     * Hooks of functions without a contract in scopes that contain nothing but SFPU code. The scope states the owner of
     * everything that such code leaves behind.
     */
    llvm::DenseSet<const llvm::Instruction*> scoped_undescribed;
};

/**
 * Replaces the borders of the operation scopes in `hooks` by a kRegisterUse for each instruction that needs one.
 *
 * An instruction belongs to the outermost inlined scope around it. Its hook states which registers the scope reads
 * there without having read or loaded them before, and which it loads there first. Loads of registers that no scope
 * reads are left out. Recorded instructions and templates of macro-operations act where they are run, on behalf of the
 * scope that runs them, if a scope of the same owner recorded them. A template counts as certain to run only if all
 * loop counts that the thread stores are known and not zero.
 *
 * @param accesses Accesses of `function`, which must outlive the result.
 * @param ignores_stale_data Whether the operation with this owner reads SFPU data registers without using what an
 *     earlier scope left there. Its reads of them are left out.
 */
[[nodiscard]] ScopedAccesses ResolveOperationScopes(
    llvm::Function& function,
    std::vector<Hook>& hooks,
    const ThreadAccesses& accesses,
    Architecture architecture,
    llvm::function_ref<bool(std::uint32_t)> ignores_stale_data);

}  // namespace tt::lint::contract
