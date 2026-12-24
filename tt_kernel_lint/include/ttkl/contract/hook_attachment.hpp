#pragma once

#include <span>
#include <string>
#include <vector>

#include "llvm/Support/Error.h"

#include "ttkl/compilation_ctx.hpp"
#include "ttkl/contract/contract_library.hpp"
#include "ttkl/contract/register_map.hpp"
#include "ttkl/sfpi_toolchain.hpp"

namespace llvm::vfs {
class FileSystem;
}  // namespace llvm::vfs

namespace tt::lint::contract {

/** Headers of one TT-Metal tree with contracts attached. The tree itself is never changed. */
class HookAttachment {
    std::vector<FileOverlay> overlays_;
    std::vector<std::string> operations_;
    RegisterMap registers_;

    HookAttachment(std::vector<FileOverlay> overlays, std::vector<std::string> operations, RegisterMap registers);

public:
    /**
     * Attaches `library` to the headers that `command` includes.
     *
     * Functions of the compute API that come as a pair `NAME` and `NAME_init` form an operation unless a group of the
     * library names them.
     *
     * @return An error when a header, a function or a parameter that the library names no longer exists, so that a
     * change of TT-Metal is noticed.
     */
    [[nodiscard]] static llvm::Expected<HookAttachment> Attach(
        const CompileCommand& command, const ContractLibrary& library, llvm::vfs::FileSystem& file_system);

    /** Replaced headers, to be passed to the frontend. */
    [[nodiscard]] std::span<const FileOverlay> overlays() const noexcept { return overlays_; }

    /** Names of the operations. The number of an owner in the generated code is an index into them. */
    [[nodiscard]] std::span<const std::string> operations() const noexcept { return operations_; }

    /** Registers that the contracts name, at their addresses in the tree. */
    [[nodiscard]] const RegisterMap& registers() const noexcept { return registers_; }
};

/** The architecture that `command` compiles for, or an error when it is not supported. */
[[nodiscard]] llvm::Expected<Architecture> ArchitectureOf(const CompileCommand& command);

}  // namespace tt::lint::contract
