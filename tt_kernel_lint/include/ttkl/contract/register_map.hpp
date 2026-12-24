#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include "ttkl/contract/contract_library.hpp"
#include "ttkl/contract/hardware_effect.hpp"

namespace tt::lint::contract {

/** Some bits of one configuration word. */
struct RegisterBits {
    StateSpace space{StateSpace::kConfig};
    std::uint32_t address{0};
    std::uint32_t mask{0};
};

/** What the contracts say about configuration registers, for one architecture. */
struct RegisterMap {
    /** Registers behind each operand field, by execution unit and field, for example `Pack::OutputFormat`. */
    std::map<std::string, std::vector<RegisterBits>> fields;
    /** Registers whose content no operation takes over from another one. */
    std::vector<RegisterBits> independent;
    /** Registers for which this is only true if the library writes them. */
    std::vector<RegisterBits> restored_by_library;
    /** Numbers of the operations whose reads of stale SFPU data registers have no effect. */
    std::set<std::uint32_t> ignores_stale_data;

    /**
     * Looks up the registers that `library` names.
     *
     * @param definitions Contents of the cfg_defines.h of the architecture.
     * @return An error when the header does not define a name.
     */
    [[nodiscard]] static llvm::Expected<RegisterMap> Resolve(
        const ContractLibrary& library, Architecture architecture, llvm::StringRef definitions);
};

}  // namespace tt::lint::contract
