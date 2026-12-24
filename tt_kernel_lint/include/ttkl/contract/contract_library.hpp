#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include "ttkl/contract/hardware_effect.hpp"

namespace tt::lint::contract {

/** Hook statements to run at the start of one LLK function. */
struct HookStatement {
    /** File name of the header, searched in the include directories of the kernel. */
    std::string header;
    std::string function;
    /** Every architecture when empty. */
    std::vector<Architecture> architectures;
    /** Hook calls. They may use the parameters of the function. */
    std::vector<std::string> hooks;
};

/** Exact text replacement in one header. */
struct HeaderRepair {
    std::string header;
    /** Every architecture when empty. */
    std::vector<Architecture> architectures;
    std::string reason;
    /** Expected number of occurrences. Any positive number when absent. */
    std::optional<unsigned> count;
    std::string published;
    std::string repaired;
};

/** Functions that load and use the shared registers of one operation. */
struct OperationGroup {
    std::string name;
    /** Header of the functions. The headers of the compute API when empty. */
    std::string header;
    /** Every architecture when empty. */
    std::vector<Architecture> architectures;
    /** Function names. A `*` matches any text. */
    std::vector<std::string> functions;
};

/** Bits of a configuration register, by the name that cfg_defines.h gives them. */
struct RegisterReference {
    std::string name;
    /** Offset from the address of the register, for registers of several words. */
    std::uint32_t word{0};
    /** Bits of the word. The mask in the header when absent. */
    std::optional<std::uint32_t> mask;
};

/** Registers that hold the value of an operand field. */
struct FieldRegisters {
    /** Execution unit and field, for example `Pack::OutputFormat`. */
    std::string field;
    /** Every architecture when empty. */
    std::vector<Architecture> architectures;
    std::vector<RegisterReference> registers;
};

/** Registers whose content no operation takes over from another one. */
struct IndependentRegisters {
    std::string reason;
    /** Every architecture when empty. */
    std::vector<Architecture> architectures;
    std::vector<RegisterReference> registers;
};

/** Contracts to attach to TT-Metal headers, and what they say about the hardware. */
struct ContractLibrary {
    std::vector<HookStatement> statements;
    std::vector<HeaderRepair> repairs;
    std::vector<OperationGroup> operations;
    std::vector<FieldRegisters> fields;
    std::vector<IndependentRegisters> independent;

    /**
     * Parses a contract file. CONTRACT_DEVELOPER_GUIDE.md describes the format.
     *
     * @param name Used in error messages.
     */
    [[nodiscard]] static llvm::Expected<ContractLibrary> Parse(llvm::StringRef name, llvm::StringRef text);

    /** The contracts that are part of the tool. */
    [[nodiscard]] static llvm::Expected<ContractLibrary> BuiltIn();

    /** Adds the contents of `other` after those of this library. */
    void Append(ContractLibrary other);
};

/** Whether an entry with these architectures is meant for `architecture`. */
[[nodiscard]] bool AppliesTo(const std::vector<Architecture>& architectures, Architecture architecture);

}  // namespace tt::lint::contract
