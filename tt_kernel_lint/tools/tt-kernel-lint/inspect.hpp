#pragma once

#include <string>

#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/compilation_ctx.hpp"

namespace tt::lint {

/** What InspectContext() prints. */
struct InspectOptions {
    /** Print the translated Clang command and the reason for every change. */
    bool print_translation{false};
    /** Dump the AST of declarations whose qualified name contains this string. Empty dumps nothing. */
    std::string ast_dump_filter;
    /** Print the warnings of Clang, not only its errors. */
    bool show_warnings{false};
};

/**
 * Translates the SFPI GCC command of `context` and parses the kernel with Clang, without checking it.
 *
 * Diagnostics of Clang go to the standard error stream.
 *
 * @return An error if the toolchain is not supported, or the command cannot be translated or parsed.
 */
[[nodiscard]] llvm::Error InspectContext(
    const Context& context, const InspectOptions& options, llvm::raw_ostream& stream);

}  // namespace tt::lint
