#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "clang/ASTMatchers/ASTMatchers.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/analysis/lowering_manager.hpp"
#include "ttkl/analysis/solver.hpp"
#include "ttkl/capture.hpp"
#include "ttkl/check/checker.hpp"
#include "ttkl/frontend.hpp"
#include "ttkl/sfpi_toolchain.hpp"
#include "ttkl/target_profile.hpp"
#include "ttkl/translator.hpp"

namespace {

namespace cl = llvm::cl;

using clang::ast_matchers::functionDecl;
using clang::ast_matchers::hasName;
using clang::ast_matchers::isDefinition;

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

std::string FormatStates(
    const tt::lint::FactSpace& space, const tt::lint::FactSet& facts, tt::lint::AttributeId attribute) {
    const std::vector<tt::lint::StateId> states{space.States(facts, attribute)};
    return llvm::join(
        llvm::map_range(
            states, [&space, attribute](tt::lint::StateId state) { return space.state_name(attribute, state); }),
        ", ");
}

void ReportFinding(
    const tt::lint::Program& program,
    const tt::lint::FactSpace& space,
    const tt::lint::KernelId& kernel,
    const tt::lint::Finding& finding) {
    const std::string_view severity{finding.severity == tt::lint::Severity::kDefinite ? "definite" : "possible"};
    const std::string& operation{program.events[finding.event].name};
    const std::string active{FormatStates(space, finding.active_states, finding.attribute)};
    const std::string rejected{FormatStates(space, finding.rejected_states, finding.attribute)};

    for (const tt::lint::SiteKey& site : finding.sites) {
        llvm::outs() << program.anchors[site.reported_site] << ": " << severity
                     << " initializer violation: " << operation << " (active: " << active << ", rejected: " << rejected
                     << ") in " << kernel.name;
        if (!kernel.variant.empty()) {
            llvm::outs() << "/" << kernel.variant;
        }
        llvm::outs() << " " << tt::lint::ThreadRoleName(kernel.role) << "\n";
    }
    if (finding.from_initial_state) {
        llvm::outs() << "note: rejected state can come from kernel entry\n";
    }
    for (const tt::lint::AnchorId origin : finding.origins) {
        llvm::outs() << program.anchors[origin] << ": note: origin of a rejected state\n";
    }
}

}  // namespace

int main(int argc, const char** argv) {
    cl::HideUnrelatedOptions(option_category);
    const bool parsed{cl::ParseCommandLineOptions(
        argc, argv, "tt-init-check: translate a TT-Metal JIT log and check kernel_main.\n", &llvm::errs())};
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

    const tt::lint::CaptureFilter filter{kernel_filter.getValue(), role};

    llvm::Expected<std::vector<tt::lint::Context>> contexts{tt::lint::ReadCaptureLog(input_log_path, filter)};
    if (!contexts) {
        llvm::errs() << "tt-init-check: " << llvm::toString(contexts.takeError()) << "\n";
        return 1;
    }
    if (contexts->empty()) {
        llvm::errs() << "tt-init-check: no matching compute-kernel commands in " << input_log_path << "\n";
        return 1;
    }

    bool failed{false};
    std::map<std::string, tt::lint::SfpiToolchain, std::less<>> toolchains;
    const auto kernel_main_matcher = functionDecl(isDefinition(), hasName("kernel_main")).bind("function");
    tt::lint::LoweringManager lowering_manager;

    for (const tt::lint::Context& context : *contexts) {
        llvm::Expected<std::string_view> compiler{tt::lint::FindSfpiCompiler(context.command())};
        if (!compiler) {
            llvm::errs() << "tt-init-check: " << llvm::toString(compiler.takeError()) << "\n";
            failed = true;
            continue;
        }
        auto toolchain = toolchains.find(*compiler);
        if (toolchain == toolchains.end()) {
            llvm::Expected<tt::lint::SfpiToolchain> opened{tt::lint::SfpiToolchain::OpenForCompiler(
                *compiler, tt::lint::WormholeSfpiProfile(), *llvm::vfs::getRealFileSystem())};
            if (!opened) {
                llvm::errs() << "tt-init-check: " << context.kernel().name << ": " << llvm::toString(opened.takeError())
                             << "\n";
                failed = true;
                continue;
            }
            toolchain = toolchains.emplace(std::string{*compiler}, std::move(*opened)).first;
        }

        llvm::Expected<tt::lint::TranslationResult> translated{
            tt::lint::TranslateSfpiCommand(context, toolchain->second)};
        if (!translated) {
            llvm::errs() << "tt-init-check: " << llvm::toString(translated.takeError()) << "\n";
            failed = true;
            continue;
        }

        tt::lint::InitializationChecker checker{lowering_manager};
        clang::ast_matchers::MatchFinder finder;
        finder.addMatcher(kernel_main_matcher, &checker);

        const std::unique_ptr<clang::tooling::FrontendActionFactory> factory{
            clang::tooling::newFrontendActionFactory(&finder)};
        const std::size_t first_root{lowering_manager.roots().size()};
        if (llvm::Error error{tt::lint::RunClangTool(translated->command, toolchain->second.overlays(), *factory)}) {
            llvm::errs() << "tt-init-check: " << context.kernel().name << ": " << llvm::toString(std::move(error))
                         << "\n";
            failed = true;
            continue;
        }

        const tt::lint::Program& program{lowering_manager.program()};
        const tt::lint::FactSpace& space{lowering_manager.fact_space()};
        const std::vector<tt::lint::ProcedureId>& roots{lowering_manager.roots()};
        for (std::size_t index{first_root}; index < roots.size(); ++index) {
            const tt::lint::SolveOptions options{.initial = lowering_manager.initial_facts(), .root = roots[index]};
            llvm::Expected<tt::lint::Solution> solution{tt::lint::Solve(program, space, options)};
            if (!solution) {
                llvm::errs() << "tt-init-check: " << context.kernel().name << ": "
                             << llvm::toString(solution.takeError()) << "\n";
                failed = true;
                continue;
            }
            for (const tt::lint::Finding& finding : solution->findings) {
                ReportFinding(program, space, context.kernel(), finding);
                failed = true;
            }
        }
    }
    return failed ? 1 : 0;
}
