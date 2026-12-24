#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"

namespace tt::lint::soundness {

/** A field of an operand group or of an operation. Flags are passed as `bool`, other fields as 32-bit numbers. */
struct FieldShape {
    llvm::StringRef name;
    bool is_flag{false};
};

/** Operands that execution unit `unit` tracks. */
struct UnitShape {
    unsigned unit{0};
    llvm::ArrayRef<FieldShape> operands;
};

/** An operation for tests. It has the form of the operations in the LLK Sanitizer. */
struct OperationShape {
    llvm::StringRef name;
    unsigned unit{0};
    bool needs_uninit{false};
    llvm::ArrayRef<FieldShape> parameters;
};

/** The four execution units with a few of their operands. */
[[nodiscard]] llvm::ArrayRef<UnitShape> Units();
/** Two or three operations for each execution unit. */
[[nodiscard]] llvm::ArrayRef<OperationShape> Operations();

/**
 * Declares the marker functions that the lowering headers emit, with the names that the compiler gives them.
 *
 * Every marker also has a short name such as `WindowOpen.1`, `Init.OperationPack.0`, `Configure.3.2`, `Unsupported.12`
 * or `SilentPush`. The part after the last dot is the window, the units, or the mask of stated fields.
 */
class MarkerFactory {
    llvm::Module& module_;
    std::string scope_;

    [[nodiscard]] std::string Scoped(llvm::StringRef name) const;
    llvm::Function* Declare(const std::string& name, const std::string& short_name, llvm::ArrayRef<bool> flags);
    llvm::Function* DeclareEvent(
        llvm::StringRef kind,
        llvm::StringRef subject,
        const std::string& short_name,
        llvm::ArrayRef<std::string> fields,
        llvm::ArrayRef<bool> flags);

public:
    /** `marker_namespace` is the namespace of the markers, for example `ttc::lowered`. */
    MarkerFactory(llvm::Module& module, llvm::StringRef marker_namespace);

    /** Hook without subject and arguments, such as `SilentPush`. */
    llvm::Function* Plain(llvm::StringRef kind);
    /** `ThreadInit` or `Unsupported` for the execution units in `units`. */
    llvm::Function* ForUnits(llvm::StringRef kind, llvm::ArrayRef<unsigned> units);
    /** `Configure` or `Reconfigure` that states the operands of `unit` whose bit in `stated` is set. */
    llvm::Function* Configure(llvm::StringRef kind, unsigned unit, std::uint32_t stated);
    /** `Init`, `Execute` or `Uninit`. The bits of `stated` select the parameters first and then the operands. */
    llvm::Function* ForOperation(llvm::StringRef kind, const OperationShape& operation, std::uint32_t stated);
    /** Hook on window `window` with an instance and, except for `WindowDrop`, a number. */
    llvm::Function* ForWindow(llvm::StringRef kind, unsigned window);
    /** `RegistersUse` or `RegistersLoad` with a mask and an owner. */
    llvm::Function* ForRegisters(llvm::StringRef kind);
    llvm::Function* Assertion();
    /** Returns the marker with the short name `name`, or nullptr if there is none. */
    llvm::Function* FromShortName(llvm::StringRef name);
};

/** Parses LLVM IR in which markers have their short names. Aborts if the text is not valid. */
[[nodiscard]] std::unique_ptr<llvm::Module> ParseWithShortNames(llvm::LLVMContext& context, llvm::StringRef text);
/** Prints `module` in the form that ParseWithShortNames accepts. */
[[nodiscard]] std::string PrintWithShortNames(const llvm::Module& module);

}  // namespace tt::lint::soundness
