#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include "ttkl/contract/diagnostics.hpp"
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
    /** Whether the hooks take the place of the call in the function that says it has no contract. */
    bool replaces_unsupported{false};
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
    /** Whether the functions only call functions of other operations, which own the registers. */
    bool delegates{false};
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
    /**
     * Whether this holds only for writes of the library, which restores the registers in time. A write in the code of
     * the kernel, or in a library function that the kernel calls directly, is then like a write to any other register.
     */
    bool only_in_library{false};
    /** Every architecture when empty. */
    std::vector<Architecture> architectures;
    std::vector<RegisterReference> registers;
};

/** Operation whose results never depend on what an earlier call left in LReg[0] to LReg[7], although it reads them. */
struct StaleDataReads {
    /** Name of an operation group, or of the compute API function of a pair. */
    std::string operation;
    std::string reason;
    /** Every architecture when empty. */
    std::vector<Architecture> architectures;
};

/**
 * What initializations take from operand fields that their hooks state.
 *
 * Without such an entry, an initialization relies on the whole value, and a later change of the field needs another
 * one.
 */
struct InitDependency {
    /** Names of operation types in namespace llk::san. */
    std::vector<std::string> operations;
    /** Execution unit and field, for example `Unpack::InputFormatA`. */
    std::vector<std::string> fields;
    /**
     * Field of the operation that states the part of the values that the initialization takes. It takes nothing from
     * the fields when this is empty. A hook that states one of the fields must state the part, too.
     */
    std::string part;
    std::string reason;
    /** Every architecture when empty. */
    std::vector<Architecture> architectures;
};

/** Operations that a kernel may leave initialized when it ends. */
struct RestoredOperations {
    /** Names of operation types in namespace llk::san. */
    std::vector<std::string> operations;
    std::string reason;
    /** Every architecture when empty. */
    std::vector<Architecture> architectures;
};

/**
 * What functions of the compute API do to the tiles of the destination register.
 *
 * A function without such an entry may write any tile.
 */
struct DestinationEffect {
    std::string reason;
    /** Hook call for the pack thread. It may use the parameters of the functions. They write no tile when it is empty.
     */
    std::string hook;
    /** Function names. A `*` matches any text. The first entry that names a function counts. */
    std::vector<std::string> functions;
};

/**
 * A field whose mismatch breaks the contract, although the kernel may still compute the right result. The verdict stays
 * a violation, and the finding becomes a warning.
 */
struct UncertainConsequence {
    /** Name of the field without its unit or operation, as reports show it. */
    std::string field;
    /** Applies only to a mismatch between two of these values. Every mismatch when empty. */
    std::vector<std::uint32_t> values;
    Category category{Category::kUnverifiedValue};
    /** Tells the author of a kernel when the mismatch matters. */
    std::string reason;
};

/** Contracts to attach to TT-Metal headers, and what they say about the hardware. */
struct ContractLibrary {
    /** C++ declarations that the published headers do not have, for namespace llk::san. */
    std::vector<std::string> declarations;
    std::vector<HookStatement> statements;
    std::vector<DestinationEffect> dest_effects;
    std::vector<HeaderRepair> repairs;
    std::vector<OperationGroup> operations;
    std::vector<FieldRegisters> fields;
    std::vector<IndependentRegisters> independent;
    std::vector<StaleDataReads> stale_data_reads;
    std::vector<InitDependency> init_dependencies;
    std::vector<RestoredOperations> restored_at_startup;
    std::vector<UncertainConsequence> uncertain_consequences;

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
