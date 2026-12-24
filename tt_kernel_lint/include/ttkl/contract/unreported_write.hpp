#pragma once

#include <vector>

#include "ttkl/contract/hook.hpp"
#include "ttkl/contract/register_map.hpp"
#include "ttkl/contract/register_scope.hpp"
#include "ttkl/contract/state_access.hpp"

namespace tt::lint::contract {

/**
 * Appends a kWrite hook for every write to persistent state that no enclosing function reports.
 *
 * Such a write changes the operand fields and the operations that it shares a bit with. The bits behind an operand
 * field come from `registers`. For a field without an entry, and for operations, they are the bits that the functions
 * stating it program anywhere in the thread. A field without an entry that nothing states may be in any register.
 *
 * A write to other bits is marked as uncovered unless the registers are independent. The same holds for a new
 * macro-operation program, because it stands for an operation without a contract. Inside an operation scope a write is
 * only uncovered when scopes of another owner write a different value to the same register.
 *
 * Functions that report their effect are trusted to report all of it. Reports inside such functions are removed when
 * they only say that there is no contract.
 */
void AddUnreportedWrites(
    const ThreadAccesses& accesses,
    const ScopedAccesses& scopes,
    const RegisterMap& registers,
    const Names& names,
    std::vector<Hook>& hooks);

}  // namespace tt::lint::contract
