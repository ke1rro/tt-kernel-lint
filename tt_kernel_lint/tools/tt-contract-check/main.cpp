#include <string>
#include <utility>
#include <vector>

#include "llvm/Support/CommandLine.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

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
    llvm::cl::OptionCategory category{"tt-contract-check options"};
    llvm::cl::opt<std::string> input_log{
        "input-log",
        llvm::cl::desc("JIT log written with TT_METAL_LOG_KERNELS_COMPILE_COMMANDS=1"),
        llvm::cl::Required,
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
};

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
    auto contexts{tt::lint::ReadCaptureLog(options.input_log, filter)};
    if (!contexts) {
        return Fail(contexts.takeError());
    }
    if (contexts->empty()) {
        llvm::errs() << "error: no matching compute kernel in '" << options.input_log << "'\n";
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
