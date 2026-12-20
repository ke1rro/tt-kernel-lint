#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/capture.hpp"
#include "ttkl/check/check_registry.hpp"
#include "ttkl/cli/config.hpp"
#include "ttkl/compilation_ctx.hpp"

namespace clang {
class ASTContext;
class ASTUnit;
}  // namespace clang

namespace tt::lint {

/** Formats a KernelId as "<name>/<variant> <role>" (or "<name> <role>" when variant is empty). */
[[nodiscard]] std::string FormatContextLabel(const KernelId& kernel);

/** Returns the presumed expansion file of `kernel_main`'s definition in `ast`, or std::nullopt if absent. */
[[nodiscard]] std::optional<std::string> FindKernelMainFile(clang::ASTContext& ast);

/** Parsed AST together with Clang frontend diagnostic counts for one compilation context. */
struct ParsedContext {
    std::unique_ptr<clang::ASTUnit> ast;
    unsigned clang_errors{0};
    unsigned clang_warnings{0};
};

/**
 * Optional backend hooks for RunLinter(), enabling deterministic unit tests without an SFPI toolchain on disk.
 * Null hooks use the production LoadCapture / SfpiToolchain / TranslateSfpiCommand / BuildAst pipeline.
 */
struct RunnerHooks {
    std::function<llvm::Expected<CaptureResult>(CaptureFormat, llvm::StringRef, const CaptureFilter&)> load_capture;
    std::function<llvm::Expected<ParsedContext>(const Context&, bool show_clang_warnings, llvm::raw_ostream& err)>
        parse_context;
};

/**
 * Executes the unified linting pipeline: loads compilation contexts, translates SFPI commands, builds each AST once,
 * filters positional source files, runs enabled LintChecks, deduplicates/promotes diagnostics, and renders output.
 *
 * Diagnostics are written to `out`; progress, summaries, runtime errors, and Clang frontend diagnostics go to `err`.
 *
 * @return Exit code: 0 (clean or warnings only), 1 (errors or runtime/parse failures), or 2 (invalid check selection).
 */
[[nodiscard]] int RunLinter(
    const LintConfig& config,
    const CheckRegistry& registry,
    llvm::raw_ostream& out,
    llvm::raw_ostream& err,
    llvm::StringRef working_directory = {},
    const RunnerHooks& hooks = {});

}  // namespace tt::lint
