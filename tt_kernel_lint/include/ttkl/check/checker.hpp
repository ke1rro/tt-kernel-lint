#pragma once

#include "llvm/Support/Error.h"

#include "ttkl/analysis/program.hpp"
#include "ttkl/analysis/solver.hpp"
#include "ttkl/compilation_ctx.hpp"

namespace clang {
class ASTContext;
}

namespace llvm {
class raw_ostream;
}

namespace tt::lint {

class ApiFactSchema;

/** One JIT context. Only anchors referenced by findings carry formatted locations, which outlive Clang. */
struct KernelAnalysis {
    Program program;
    Solution solution;
};

/** Resolves one kernel entry and solves its reachable CFGs using a single compute thread's schema.
 *  Returns a source-located error when an indirect call target cannot be established.
 */
[[nodiscard]] llvm::Expected<KernelAnalysis> AnalyzeKernel(clang::ASTContext& context, const ApiFactSchema& schema);

/** Renders all violations, including exit guards, using the schema that produced the analysis. */
void ReportFindings(
    llvm::raw_ostream& output, const KernelAnalysis& analysis, const FactSpace& space, const KernelId& kernel);

}  // namespace tt::lint
