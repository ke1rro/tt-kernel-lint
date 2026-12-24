#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/InstrTypes.h"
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
    /** Whether a kernel may end before the operation is uninitialized. */
    bool may_stay_open{false};
};

/** The four execution units with a few of their operands. */
[[nodiscard]] llvm::ArrayRef<UnitShape> Units();
/** Two or three operations for each execution unit. */
[[nodiscard]] llvm::ArrayRef<OperationShape> Operations();

/**
 * Declares the marker functions of sanitizer_api.h with the names that the compiler gives them.
 *
 * Every marker also has a short name such as `WindowOpen.1`, `Init.OperationPack.0`, `Configure.3.2`, `ThreadInit.12`,
 * `OperationEnter.7.1` or `SilentPush`. The numbers are the window, the units, the owner with its template arguments,
 * or the mask of stated fields.
 */
class MarkerFactory {
    llvm::Module& module_;

    llvm::Function* Declare(const std::string& name, const std::string& short_name, llvm::ArrayRef<bool> flags);
    llvm::Function* DeclareEvent(
        llvm::StringRef kind,
        llvm::StringRef subject,
        const std::string& short_name,
        llvm::ArrayRef<std::string> fields,
        llvm::ArrayRef<bool> flags);

public:
    explicit MarkerFactory(llvm::Module& module) : module_(module) {}

    /** Hook without subject and arguments, such as `SilentPush` or `Unsupported`. */
    llvm::Function* Plain(llvm::StringRef kind);
    /** `ThreadInit` of a thread with the execution units in `units`. */
    llvm::Function* ThreadInit(llvm::ArrayRef<unsigned> units);
    /** `Configure` or `Reconfigure` that states the operands of `unit` whose bit in `stated` is set. */
    llvm::Function* Configure(llvm::StringRef kind, unsigned unit, std::uint32_t stated);
    /** `Init`, `Execute` or `Uninit`. The bits of `stated` select the parameters first and then the operands. */
    llvm::Function* ForOperation(llvm::StringRef kind, const OperationShape& operation, std::uint32_t stated);
    /** Hook on window `window` with an instance and, except for `WindowDrop`, a number. */
    llvm::Function* ForWindow(llvm::StringRef kind, unsigned window);
    /** `OperationEnter` or `OperationLeave` of a function whose owner has the number `owner` and these arguments. */
    llvm::Function* ForScope(llvm::StringRef kind, unsigned owner, llvm::ArrayRef<unsigned> arguments = {});
    llvm::Function* Assertion();
    /** Returns the marker with the short name `name`, or nullptr if there is none. */
    llvm::Function* FromShortName(llvm::StringRef name);
};

/** Returns the short name of the marker that `call` calls, or an empty text if it calls something else. */
[[nodiscard]] llvm::StringRef ShortNameOf(const llvm::CallBase& call);

/**
 * Gives every instruction the debug location that it has after inlining.
 *
 * What runs between an `OperationEnter` and its `OperationLeave` becomes one inlined function. So does every other
 * hook, and the function of an `Init` or a `Configure` includes the SETC16 words that directly follow it. Does nothing
 * in a function without scopes and without such words. The scopes must be balanced on every path.
 */
void DescribeScopes(llvm::Function& function);

/**
 * Parses LLVM IR in which markers have their short names, and describes the scopes of functions that have no debug
 * information. Aborts if the text is not valid. Markers need no declaration.
 */
[[nodiscard]] std::unique_ptr<llvm::Module> ParseWithShortNames(llvm::LLVMContext& context, llvm::StringRef text);
/** Prints `module` in the form that ParseWithShortNames accepts. */
[[nodiscard]] std::string PrintWithShortNames(const llvm::Module& module);

}  // namespace tt::lint::soundness
