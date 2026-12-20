#include <optional>
#include <string>

#include "llvm/Support/CommandLine.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/check/check_registry.hpp"
#include "ttkl/cli/config.hpp"
#include "ttkl/cli/runner.hpp"
#include "ttkl/compilation_ctx.hpp"

namespace {

namespace cl = llvm::cl;

cl::OptionCategory option_category{"tt-init-check options"};

cl::opt<std::string> input_log_path{
    "input-log",
    cl::desc("TT-Metal JIT log with 'g++ compile cmd:' lines"),
    cl::value_desc("path"),
    cl::init(""),
    cl::cat(option_category)};

cl::opt<std::string> kernel_filter{
    "kernel", cl::desc("Kernel name or NAME/VARIANT"), cl::value_desc("name"), cl::init(""), cl::cat(option_category)};

cl::opt<std::string> role_filter{
    "role",
    cl::desc("TRISC role: unpack, math, or pack"),
    cl::value_desc("role"),
    cl::init(""),
    cl::cat(option_category)};

}  // namespace

int main(int argc, const char** argv) {
    const llvm::InitLLVM init{argc, argv};
    cl::HideUnrelatedOptions(option_category);
    const bool parsed{cl::ParseCommandLineOptions(
        argc, argv, "tt-init-check: deprecated shim; use 'ttkl --jit-log ...'.\n", &llvm::errs())};
    if (!parsed) {
        return 2;
    }

    if (input_log_path.empty()) {
        llvm::errs() << "tt-init-check: --input-log is required\n";
        return 2;
    }

    std::optional<tt::lint::ThreadRole> role;
    if (!role_filter.empty()) {
        role = tt::lint::ParseThreadRole(role_filter);
        if (!role.has_value()) {
            llvm::errs() << "tt-init-check: unknown role '" << role_filter << "'\n";
            return 2;
        }
    }

    llvm::errs() << "warning: tt-init-check is deprecated; use 'ttkl --jit-log ...'\n";

    tt::lint::LintConfig config;
    config.jit_log = input_log_path.getValue();
    config.kernel = kernel_filter.getValue();
    config.role = role;
    config.warnings_as_errors = "*";

    const tt::lint::CheckRegistry registry{tt::lint::CheckRegistry::CreateDefault()};
    return tt::lint::RunLinter(config, registry, llvm::outs(), llvm::errs());
}
