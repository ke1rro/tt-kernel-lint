#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include "inspect.hpp"
#include "ttkl/capture.hpp"
#include "ttkl/contract/checker.hpp"

namespace {

using tt::lint::contract::AllRules;
using tt::lint::contract::CheckOptions;
using tt::lint::contract::ContractChecker;
using tt::lint::contract::ContractLibrary;
using tt::lint::contract::DiagnosticPolicy;
using tt::lint::contract::Finding;
using tt::lint::contract::FindRule;
using tt::lint::contract::RuleFilter;
using tt::lint::contract::Severity;
using tt::lint::contract::ThreadReport;
using tt::lint::contract::Verdict;

constexpr int kSatisfiedStatus{0};
constexpr int kViolationStatus{1};
constexpr int kFailureStatus{2};
constexpr int kUndecidedStatus{3};

constexpr const char* kOverview{
    "Checks TT-Metal compute kernels against the contracts of the LLK library.\n\n"
    "Exit status:\n"
    "  0  every requirement holds under the assumptions of the contracts\n"
    "  1  there is an error: some requirement is violated, at least on some path\n"
    "  2  some context could not be analyzed, or the command line is wrong\n"
    "  3  there is no error, but something is not proven: a warning, a requirement that is undecided or depends on "
    "data "
    "that the thread receives, code that is not covered, or an error that --checks hides\n"};

enum class OutputFormat : std::uint8_t { kText, kJson, kSarif };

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
            clEnumValN(OutputFormat::kJson, "json", "one JSON object for each thread"),
            clEnumValN(OutputFormat::kSarif, "sarif", "one SARIF 2.1.0 log for editors and code scanning")),
        llvm::cl::init(OutputFormat::kText),
        llvm::cl::cat(category)};
    llvm::cl::opt<std::string> checks{
        "checks",
        llvm::cl::desc("Rules to print as text or SARIF, as comma-separated globs. '-' excludes, the last match wins"),
        llvm::cl::value_desc("globs"),
        llvm::cl::init("*"),
        llvm::cl::cat(category)};
    llvm::cl::opt<std::string> warnings_as_errors{
        "warnings-as-errors",
        llvm::cl::desc("Rules whose warnings count as errors, as comma-separated globs"),
        llvm::cl::value_desc("globs"),
        llvm::cl::cat(category)};
    llvm::cl::opt<bool> list_checks{
        "list-checks", llvm::cl::desc("List all rules that --checks accepts"), llvm::cl::cat(category)};
    llvm::cl::opt<std::string> explain{
        "explain", llvm::cl::desc("Explain a rule"), llvm::cl::value_desc("rule"), llvm::cl::cat(category)};
    llvm::cl::opt<bool> verbose{
        "verbose",
        llvm::cl::desc("Also print what is undecided or not covered, and the calls inside the library"),
        llvm::cl::cat(category)};
    llvm::cl::opt<llvm::cl::boolOrDefault> use_color{
        "use-color", llvm::cl::desc("Use colors. The default is to use them on a terminal"), llvm::cl::cat(category)};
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

int StatusOf(const ThreadReport& report, const DiagnosticPolicy& policy) {
    if (report.Overall() == Verdict::kSatisfied) {
        return kSatisfiedStatus;
    }
    const bool has_error{llvm::any_of(report.findings, [&](const Finding& finding) {
        return policy.shown.Matches(finding.id) && policy.Apply(finding.id, finding.severity) == Severity::kError;
    })};
    return has_error ? kViolationStatus : kUndecidedStatus;
}

int PrintRules(const std::string& id) {
    if (id.empty()) {
        for (const auto& rule : AllRules()) {
            llvm::outs() << rule.id << '\n';
        }
        return kSatisfiedStatus;
    }
    const auto* const rule{FindRule(id)};
    if (rule == nullptr) {
        llvm::errs() << "error: unknown rule '" << id << "', see --list-checks\n";
        return kFailureStatus;
    }
    llvm::outs() << rule->id << "\n\n" << rule->summary << '\n' << rule->advice << '\n';
    return kSatisfiedStatus;
}

llvm::Expected<DiagnosticPolicy> ReadPolicy(const CommandLine& options) {
    auto shown{RuleFilter::Parse(options.checks.getValue())};
    if (!shown) {
        return shown.takeError();
    }
    auto promoted{RuleFilter::Parse(options.warnings_as_errors.getValue())};
    if (!promoted) {
        return promoted.takeError();
    }
    return DiagnosticPolicy{std::move(*shown), std::move(*promoted)};
}

struct Totals {
    std::size_t errors{0};
    std::size_t warnings{0};
    std::size_t satisfied{0};
    std::size_t failed{0};
    std::vector<ThreadReport> reports;

    void Add(const ThreadReport& report, const DiagnosticPolicy& policy) {
        satisfied += report.Overall() == Verdict::kSatisfied ? 1 : 0;
        for (const auto& finding : report.findings) {
            const auto severity{policy.Apply(finding.id, finding.severity)};
            errors += severity == Severity::kError ? 1 : 0;
            warnings += severity == Severity::kWarning ? 1 : 0;
        }
    }
};

int Combine(const int left, const int right) {
    for (const int status : {kViolationStatus, kFailureStatus, kUndecidedStatus}) {
        if (left == status || right == status) {
            return status;
        }
    }
    return kSatisfiedStatus;
}

int CheckContext(
    ContractChecker& checker,
    const tt::lint::Context& context,
    const CommandLine& options,
    const DiagnosticPolicy& policy,
    Totals& totals) {
    const auto describe{[&](llvm::Error error) {
        const auto& kernel{context.kernel()};
        llvm::errs() << kernel.name << '/' << kernel.variant << ' ' << tt::lint::ThreadRoleName(kernel.role) << ": ";
        return Fail(std::move(error));
    }};
    if (options.Inspects()) {
        const tt::lint::InspectOptions inspected{
            options.print_translation, options.ast_dump_filter.getValue(), options.clang_warnings};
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
        ++totals.failed;
        return describe(report.takeError());
    }
    totals.Add(*report, policy);
    const auto status{StatusOf(*report, policy)};
    switch (options.format.getValue()) {
        case OutputFormat::kText: {
            const bool is_terminal{llvm::outs().is_displayed() && llvm::outs().has_colors()};
            const auto choice{options.use_color.getValue()};
            const bool color{choice == llvm::cl::BOU_UNSET ? is_terminal : choice == llvm::cl::BOU_TRUE};
            llvm::outs().enable_colors(color);
            if (color) {
                llvm::WithColor::setAutoDetectFunction([](const llvm::raw_ostream&) { return true; });
            }
            PrintText(*report, llvm::outs(), {policy, options.verbose, color});
            break;
        }
        case OutputFormat::kJson: PrintJson(*report, llvm::outs(), policy); break;
        case OutputFormat::kSarif: totals.reports.push_back(std::move(*report)); break;
    }
    return status;
}

}  // namespace

int main(int argc, char** argv) {
    const llvm::InitLLVM setup{argc, argv};
    CommandLine options;
    llvm::cl::HideUnrelatedOptions(options.category);
    if (!llvm::cl::ParseCommandLineOptions(argc, argv, kOverview, &llvm::errs())) {
        return kFailureStatus;
    }
    if (options.list_checks || !options.explain.empty()) {
        return PrintRules(options.explain);
    }
    auto policy{ReadPolicy(options)};
    if (!policy) {
        return Fail(policy.takeError());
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
    const std::string input{has_log ? options.input_log.getValue() : options.compile_commands.getValue()};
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
    Totals totals;
    int status{kSatisfiedStatus};
    for (const auto& context : *contexts) {
        status = Combine(status, CheckContext(checker, context, options, *policy, totals));
    }
    if (options.format == OutputFormat::kSarif) {
        PrintSarif(totals.reports, llvm::outs(), totals.failed == 0, *policy);
    } else if (options.format == OutputFormat::kText && contexts->size() > 1 && !options.Inspects()) {
        llvm::outs() << contexts->size() << " threads: " << totals.errors << " errors, " << totals.warnings
                     << " warnings, " << totals.satisfied << " satisfied, " << totals.failed << " not analyzed\n";
    }
    return status;
}
