#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "llvm/Support/CommandLine.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include "inspect.hpp"
#include "ttkl/capture.hpp"
#include "ttkl/contract/checker.hpp"

namespace {

using tt::lint::contract::CheckOptions;
using tt::lint::contract::ContractChecker;
using tt::lint::contract::ContractLibrary;
using tt::lint::contract::Verdict;

constexpr int kSatisfiedStatus{0};
constexpr int kViolationStatus{1};
constexpr int kFailureStatus{2};
constexpr int kUndecidedStatus{3};

constexpr const char* kOverview{
    "Checks TT-Metal compute kernels against the contracts of the LLK library.\n\n"
    "Exit status:\n"
    "  0  every requirement holds under the assumptions of the contracts\n"
    "  1  some requirement is violated, at least on some path\n"
    "  2  some context could not be analyzed, or the command line is wrong\n"
    "  3  some requirement is undecided or depends on data that the thread receives, or some code is not covered\n"};

enum class OutputFormat : std::uint8_t { kText, kJson };

struct CommandLine {
    llvm::cl::OptionCategory category{"tt-kernel-lint options"};
    llvm::cl::opt<std::string> input_log{
        "input-log",
        llvm::cl::desc("JIT log written with TT_METAL_LOG_KERNELS_COMPILE_COMMANDS=1"),
        llvm::cl::value_desc("file"),
        llvm::cl::cat(category)};
    llvm::cl::alias jit_log{"jit-log", llvm::cl::desc("Alias for --input-log"), llvm::cl::aliasopt(input_log)};
    llvm::cl::opt<std::string> compile_commands{
        "compile-commands",
        llvm::cl::desc("compile_commands.json with the SFPI GCC commands, for example from bear"),
        llvm::cl::value_desc("file"),
        llvm::cl::cat(category)};
    llvm::cl::opt<std::string> kernel{
        "kernel", llvm::cl::desc("Check only this kernel, as NAME or NAME/VARIANT"), llvm::cl::cat(category)};
    llvm::cl::opt<std::string> role{
        "role", llvm::cl::desc("Check only this thread: unpack, math or pack"), llvm::cl::cat(category)};
    llvm::cl::opt<OutputFormat> format{
        "format",
        llvm::cl::desc("Output format"),
        llvm::cl::values(
            clEnumValN(OutputFormat::kText, "text", "diagnostics for people"),
            clEnumValN(OutputFormat::kJson, "json", "one JSON object for each thread")),
        llvm::cl::init(OutputFormat::kText),
        llvm::cl::cat(category)};
    llvm::cl::list<std::string> contracts{
        "contracts", llvm::cl::desc("File with contracts in addition to the built-in ones"), llvm::cl::cat(category)};
    llvm::cl::opt<unsigned> partition_limit{
        "partition-limit",
        llvm::cl::desc("Abstract states kept apart in a block before they are joined"),
        llvm::cl::init(CheckOptions{}.partition_limit),
        llvm::cl::cat(category)};
    llvm::cl::opt<bool> path_insensitive{
        "path-insensitive", llvm::cl::desc("Join all states at every block"), llvm::cl::cat(category)};
    llvm::cl::opt<bool> print_ir{
        "print-ir", llvm::cl::desc("Print the IR that would be analyzed and stop"), llvm::cl::cat(category)};
    llvm::cl::opt<bool> parse_only{
        "parse-only",
        llvm::cl::desc("Translate the commands and parse the kernels with Clang, without checking them"),
        llvm::cl::cat(category)};
    llvm::cl::opt<bool> print_translation{
        "print-translation",
        llvm::cl::desc("With --parse-only: print each translated command and the reason for every change"),
        llvm::cl::cat(category)};
    llvm::cl::opt<std::string> ast_dump_filter{
        "ast-dump-filter",
        llvm::cl::desc("With --parse-only: dump the AST of declarations whose qualified name contains this string"),
        llvm::cl::cat(category)};
    llvm::cl::opt<bool> clang_warnings{
        "clang-warnings",
        llvm::cl::desc("With --parse-only: print the warnings of Clang, not only its errors"),
        llvm::cl::cat(category)};

    [[nodiscard]] bool Inspects() const {
        return parse_only || print_translation || !ast_dump_filter.empty() || clang_warnings;
    }
};

void WarnAboutLeakingEnvironment() {
    for (const auto* const variable : {"CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH"}) {
        if (const char* const value{std::getenv(variable)}; value != nullptr && *value != '\0') {
            llvm::errs() << "warning: " << variable << " is set, so Clang adds it to every include path\n";
        }
    }
}

int Fail(llvm::Error error) {
    llvm::errs() << "error: " << toString(std::move(error)) << '\n';
    return kFailureStatus;
}

llvm::Expected<ContractLibrary> LoadContracts(const std::vector<std::string>& paths) {
    auto library{ContractLibrary::BuiltIn()};
    if (!library) {
        return library.takeError();
    }
    for (const auto& path : paths) {
        auto buffer{llvm::MemoryBuffer::getFile(path)};
        if (!buffer) {
            return llvm::createFileError(path, buffer.getError());
        }
        auto extension{ContractLibrary::Parse(path, (*buffer)->getBuffer())};
        if (!extension) {
            return extension.takeError();
        }
        library->Append(std::move(*extension));
    }
    return library;
}

int StatusOf(const Verdict verdict) {
    switch (verdict) {
        case Verdict::kSatisfied: return kSatisfiedStatus;
        case Verdict::kConditional:
        case Verdict::kIncomplete:
        case Verdict::kUndecided: return kUndecidedStatus;
        case Verdict::kPossibleViolation:
        case Verdict::kViolation: return kViolationStatus;
    }
    return kFailureStatus;
}

int Combine(const int left, const int right) {
    for (const int status : {kViolationStatus, kFailureStatus, kUndecidedStatus}) {
        if (left == status || right == status) {
            return status;
        }
    }
    return kSatisfiedStatus;
}

int CheckContext(ContractChecker& checker, const tt::lint::Context& context, const CommandLine& options) {
    const auto describe{[&](llvm::Error error) {
        const auto& kernel{context.kernel()};
        llvm::errs() << kernel.name << '/' << kernel.variant << ' ' << tt::lint::ThreadRoleName(kernel.role) << ": ";
        return Fail(std::move(error));
    }};
    if (options.Inspects()) {
        const tt::lint::InspectOptions inspected{
            options.print_translation, options.ast_dump_filter, options.clang_warnings};
        auto error{tt::lint::InspectContext(context, inspected, llvm::outs())};
        return error ? describe(std::move(error)) : kSatisfiedStatus;
    }
    if (options.print_ir) {
        auto lowered{checker.Lower(context)};
        if (!lowered) {
            return describe(lowered.takeError());
        }
        lowered->module->print(llvm::outs(), nullptr);
        return kSatisfiedStatus;
    }
    auto report{checker.Check(context)};
    if (!report) {
        return describe(report.takeError());
    }
    if (options.format == OutputFormat::kJson) {
        PrintJson(*report, llvm::outs());
    } else {
        PrintText(*report, llvm::outs());
    }
    return StatusOf(report->Overall());
}

}  // namespace

int main(int argc, char** argv) {
    const llvm::InitLLVM setup{argc, argv};
    CommandLine options;
    llvm::cl::HideUnrelatedOptions(options.category);
    if (!llvm::cl::ParseCommandLineOptions(argc, argv, kOverview, &llvm::errs())) {
        return kFailureStatus;
    }
    tt::lint::CaptureFilter filter;
    filter.kernel = options.kernel.getValue();
    filter.role = tt::lint::ParseThreadRole(options.role);
    if (!options.role.empty() && !filter.role) {
        llvm::errs() << "error: unknown role '" << options.role << "'; expected unpack, math or pack\n";
        return kFailureStatus;
    }
    if (options.input_log.empty() == options.compile_commands.empty()) {
        llvm::errs() << "error: give exactly one of --input-log and --compile-commands\n";
        return kFailureStatus;
    }
    WarnAboutLeakingEnvironment();
    const bool has_log{!options.input_log.empty()};
    const std::string& input{has_log ? options.input_log : options.compile_commands};
    auto contexts{has_log ? tt::lint::ReadCaptureLog(input, filter) : tt::lint::ReadCompilationDatabase(input, filter)};
    if (!contexts) {
        return Fail(contexts.takeError());
    }
    if (contexts->empty()) {
        llvm::errs() << "error: no matching compute kernel in '" << input << "'\n";
        return kFailureStatus;
    }
    auto library{LoadContracts(options.contracts)};
    if (!library) {
        return Fail(library.takeError());
    }
    ContractChecker checker{std::move(*library), {options.partition_limit, !options.path_insensitive}};
    int status{kSatisfiedStatus};
    for (const auto& context : *contexts) {
        status = Combine(status, CheckContext(checker, context, options));
    }
    return status;
}
