#include <cstdlib>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include "inspect.hpp"
#include "ttkl/capture.hpp"
#include "ttkl/cli/config.hpp"
#include "ttkl/cli/live_capture.hpp"
#include "ttkl/contract/checker.hpp"

namespace {

using tt::lint::LintConfig;
using tt::lint::OutputFormat;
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
    "that the thread receives, code that is not covered, or an error that --checks hides\n\n"
    "With 'capture -- COMMAND', the JIT commands of a host program are captured, 'check' checks the capture, and "
    "'-- COMMAND' does both.\n\n"
    "The settings Checks, WarningsAsErrors, Format and Quiet are also read from the file .tt-kernel-lint.yaml in the "
    "current "
    "directory or the nearest parent that has one. The options of the command line have priority.\n"};

enum class Subcommand : std::uint8_t { kNone, kCapture, kCheck };

struct Settings {
    OutputFormat format{OutputFormat::kText};
    DiagnosticPolicy policy;
};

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
        llvm::cl::desc("compile_commands.json with the SFPI GCC commands, or its directory"),
        llvm::cl::value_desc("file"),
        llvm::cl::cat(category)};
    llvm::cl::alias database{"p", llvm::cl::desc("Alias for --compile-commands"), llvm::cl::aliasopt(compile_commands)};
    llvm::cl::opt<std::string> capture_dir{
        "capture-dir",
        llvm::cl::desc("Directory of a live capture. The default is TTKL_CAPTURE_DIR or .ttkl-capture"),
        llvm::cl::value_desc("dir"),
        llvm::cl::cat(category)};
    llvm::cl::alias output_dir{"o", llvm::cl::desc("Alias for --capture-dir"), llvm::cl::aliasopt(capture_dir)};
    llvm::cl::opt<bool> keep_going{
        "keep-going", llvm::cl::desc("Continue if the captured command fails"), llvm::cl::cat(category)};
    llvm::cl::opt<bool> quiet{
        "quiet", llvm::cl::desc("Do not show the output of the captured command"), llvm::cl::cat(category)};
    llvm::cl::alias quiet_alias{"q", llvm::cl::desc("Alias for --quiet"), llvm::cl::aliasopt(quiet)};
    llvm::cl::list<std::string> source_files{
        llvm::cl::Positional, llvm::cl::desc("[source files of kernels]"), llvm::cl::cat(category)};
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
    llvm::cl::opt<std::string> config_file{
        "config-file",
        llvm::cl::desc("Read this file instead of the nearest .tt-kernel-lint.yaml"),
        llvm::cl::value_desc("path"),
        llvm::cl::cat(category)};
    llvm::cl::opt<bool> no_config{
        "no-config", llvm::cl::desc("Do not look for a .tt-kernel-lint.yaml"), llvm::cl::cat(category)};
    llvm::cl::opt<bool> dump_config{
        "dump-config", llvm::cl::desc("Print the settings in effect as a configuration file"), llvm::cl::cat(category)};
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

llvm::Expected<DiagnosticPolicy> ReadPolicy(const LintConfig& settings) {
    auto shown{RuleFilter::Parse(settings.checks)};
    if (!shown) {
        return shown.takeError();
    }
    auto promoted{RuleFilter::Parse(settings.warnings_as_errors)};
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

void PrintFailure(const tt::lint::KernelId& kernel, const std::string& message) {
    llvm::outs() << llvm::json::Value(
                        llvm::json::Object{
                            {"kernel", kernel.name},
                            {"variant", kernel.variant},
                            {"role", llvm::StringRef{tt::lint::ThreadRoleName(kernel.role)}},
                            {"verdict", "not-analyzed"},
                            {"error", llvm::json::fixUTF8(message)}})
                 << '\n';
}

int CheckContext(
    ContractChecker& checker,
    const tt::lint::Context& context,
    const CommandLine& options,
    const Settings& settings,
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
        const auto message{toString(report.takeError())};
        if (settings.format == OutputFormat::kJson) {
            PrintFailure(context.kernel(), message);
        }
        return describe(llvm::createStringError(llvm::inconvertibleErrorCode(), message));
    }
    totals.Add(*report, settings.policy);
    const auto status{StatusOf(*report, settings.policy)};
    switch (settings.format) {
        case OutputFormat::kText: {
            const bool is_terminal{llvm::outs().is_displayed() && llvm::outs().has_colors()};
            const auto choice{options.use_color.getValue()};
            const bool color{choice == llvm::cl::BOU_UNSET ? is_terminal : choice == llvm::cl::BOU_TRUE};
            llvm::outs().enable_colors(color);
            if (color) {
                llvm::WithColor::setAutoDetectFunction([](const llvm::raw_ostream&) { return true; });
            }
            PrintText(*report, llvm::outs(), {settings.policy, options.verbose, color});
            break;
        }
        case OutputFormat::kJson: PrintJson(*report, llvm::outs(), settings.policy); break;
        case OutputFormat::kSarif: totals.reports.push_back(std::move(*report)); break;
    }
    return status;
}

struct Invocation {
    Subcommand subcommand{Subcommand::kNone};
    std::vector<const char*> arguments;
    bool has_command{false};
    std::vector<std::string> command;
};

Invocation SplitArguments(const llvm::ArrayRef<char*> arguments) {
    const auto* const separator{
        llvm::find_if(arguments, [](const char* const argument) { return llvm::StringRef{argument} == "--"; })};
    Invocation result;
    result.arguments.assign(arguments.begin(), separator);
    result.has_command = separator != arguments.end();
    if (result.has_command) {
        result.command.assign(std::next(separator), arguments.end());
    }
    const llvm::StringRef name{result.arguments.size() > 1 ? result.arguments[1] : ""};
    if (name == "capture" || name == "check") {
        result.subcommand = name == "capture" ? Subcommand::kCapture : Subcommand::kCheck;
        result.arguments.erase(std::next(result.arguments.begin()));
    }
    return result;
}

const char* FindUsageError(const Invocation& invocation, const CommandLine& options) {
    const bool has_input{!options.input_log.empty() || !options.compile_commands.empty()};
    const bool is_capture{invocation.subcommand == Subcommand::kCapture};
    if (invocation.has_command ? invocation.command.empty() : is_capture) {
        return "expected a command after '--'";
    }
    if (invocation.has_command && invocation.subcommand == Subcommand::kCheck) {
        return "'check' does not accept a command, use 'tt-kernel-lint -- COMMAND' to capture and check";
    }
    if (is_capture && !options.source_files.empty()) {
        return "'capture' does not accept source files";
    }
    if (has_input && (invocation.has_command || !options.capture_dir.empty())) {
        return "--input-log and --compile-commands cannot be combined with --capture-dir or a command";
    }
    return nullptr;
}

std::optional<std::string> ReadEnvironment(const llvm::StringRef name) {
    const char* const value{std::getenv(name.str().c_str())};
    return value != nullptr && *value != '\0' ? std::optional<std::string>{value} : std::nullopt;
}

std::string CaptureDirectory(const CommandLine& options) {
    const auto fallback{ReadEnvironment(tt::lint::kCaptureDirEnvVar).value_or(tt::lint::kDefaultCaptureDir.str())};
    return options.capture_dir.empty() ? fallback : options.capture_dir.getValue();
}

tt::lint::CliOptions ConfigurationOptions(const CommandLine& options, const bool requires_input) {
    tt::lint::CliOptions result;
    if (options.checks.getNumOccurrences() != 0) {
        result.checks = options.checks.getValue();
    }
    if (options.warnings_as_errors.getNumOccurrences() != 0) {
        result.warnings_as_errors = options.warnings_as_errors.getValue();
    }
    if (options.format.getNumOccurrences() != 0) {
        result.format = tt::lint::OutputFormatName(options.format.getValue());
    }
    if (options.quiet.getNumOccurrences() != 0) {
        result.quiet = options.quiet.getValue();
    }
    result.jit_log = options.input_log.getValue();
    result.compile_commands = options.compile_commands.getValue();
    result.source_files.assign(options.source_files.begin(), options.source_files.end());
    result.kernel = options.kernel.getValue();
    result.role = options.role.getValue();
    result.config_file = options.config_file.getValue();
    result.no_config = options.no_config.getValue();
    result.require_input = requires_input;
    return result;
}

void PrintCapture(const tt::lint::LiveCaptureResult& result) {
    const auto& verification{result.verification};
    for (const auto& warning : verification.warnings) {
        llvm::errs() << "warning: " << warning << '\n';
    }
    for (const auto& error : verification.errors) {
        llvm::errs() << "error: " << error << '\n';
    }
    for (const auto& context : verification.contexts) {
        const auto name{
            context.kernel.name + "/" + context.kernel.variant + " " +
            std::string{tt::lint::ThreadRoleName(context.kernel.role)}};
        if (!context.translation_error.empty()) {
            llvm::errs() << "error: " << name << ": " << context.translation_error << '\n';
        }
        for (const auto& file : context.missing_files) {
            llvm::errs() << "error: " << name << ": the capture has no '" << file << "'\n";
        }
    }
    llvm::errs() << "captured " << verification.contexts.size() << " threads in " << result.capture_dir << '\n';
}

int Capture(const Invocation& invocation, const CommandLine& options, const LintConfig& config) {
    tt::lint::LiveCaptureOptions capture;
    capture.output_dir = CaptureDirectory(options);
    capture.command = invocation.command;
    capture.shim_executable = tt::lint::FindCaptureShim(invocation.arguments.front()).value_or("");
    capture.keep_going = options.keep_going.getValue();
    capture.tee_to_terminal = !config.quiet;
    const bool shares_output{config.format == OutputFormat::kText};
    auto result{RunLiveCapture(capture, shares_output ? llvm::outs() : llvm::errs(), llvm::errs())};
    if (!result) {
        return Fail(result.takeError());
    }
    PrintCapture(*result);
    if (result->child_exit_code != 0 && !options.keep_going) {
        llvm::errs() << "error: the captured command exited with status " << result->child_exit_code << '\n';
        return kFailureStatus;
    }
    const bool continues{invocation.subcommand != Subcommand::kCapture && !result->verification.contexts.empty()};
    return continues || result->verification.ok() ? kSatisfiedStatus : kFailureStatus;
}

bool IsSelected(const tt::lint::Context& context, const LintConfig& config, const llvm::StringRef directory) {
    if (config.source_files.empty()) {
        return true;
    }
    const auto wrapper{InspectTriscWrapper(context)};
    const auto root{llvm::sys::path::parent_path(context.command().directory)};
    return wrapper && tt::lint::MatchesSourceFilter(wrapper->kernel_source, root, config.source_files, directory);
}

int Lint(const CommandLine& options, const LintConfig& config, const llvm::StringRef directory) {
    auto policy{ReadPolicy(config)};
    if (!policy) {
        return Fail(policy.takeError());
    }
    const Settings settings{config.format, std::move(*policy)};
    WarnAboutLeakingEnvironment();
    const bool has_log{!config.jit_log.empty()};
    const auto& input{has_log ? config.jit_log : config.compile_commands};
    const auto format{has_log ? tt::lint::CaptureFormat::kJitLog : tt::lint::CaptureFormat::kCompileCommands};
    auto capture{LoadCapture(format, input, {config.kernel, config.role})};
    if (!capture) {
        return Fail(capture.takeError());
    }
    for (const auto& error : capture->errors) {
        llvm::errs() << "error: " << error << '\n';
    }
    std::vector<const tt::lint::Context*> contexts;
    for (const auto& context : capture->contexts) {
        if (IsSelected(context, config, directory)) {
            contexts.push_back(&context);
        }
    }
    if (contexts.empty()) {
        llvm::errs() << "error: no matching compute kernel in '" << input << "'\n";
        return kFailureStatus;
    }
    auto library{LoadContracts({options.contracts.begin(), options.contracts.end()})};
    if (!library) {
        return Fail(library.takeError());
    }
    ContractChecker checker{std::move(*library), {options.partition_limit, !options.path_insensitive}};
    Totals totals;
    totals.failed = capture->errors.size();
    int status{capture->errors.empty() ? kSatisfiedStatus : kFailureStatus};
    for (const auto* const context : contexts) {
        status = Combine(status, CheckContext(checker, *context, options, settings, totals));
    }
    if (settings.format == OutputFormat::kSarif) {
        PrintSarif(totals.reports, llvm::outs(), totals.failed == 0, settings.policy);
    } else if (settings.format == OutputFormat::kText && contexts.size() > 1 && !options.Inspects()) {
        llvm::outs() << contexts.size() << " threads: " << totals.errors << " errors, " << totals.warnings
                     << " warnings, " << totals.satisfied << " satisfied, " << totals.failed << " not analyzed\n";
    }
    return status;
}

}  // namespace

int main(int argc, char** argv) {
    const llvm::InitLLVM setup{argc, argv};
    const auto invocation{SplitArguments({argv, static_cast<std::size_t>(argc)})};
    CommandLine options;
    llvm::cl::HideUnrelatedOptions(options.category);
    const auto count{static_cast<int>(invocation.arguments.size())};
    if (!llvm::cl::ParseCommandLineOptions(count, invocation.arguments.data(), kOverview, &llvm::errs())) {
        return kFailureStatus;
    }
    if (options.list_checks || !options.explain.empty()) {
        return PrintRules(options.explain);
    }
    if (const auto* const problem{FindUsageError(invocation, options)}) {
        llvm::errs() << "error: " << problem << '\n';
        return kFailureStatus;
    }
    const bool uses_capture{
        invocation.has_command || !options.capture_dir.empty() ||
        (invocation.subcommand == Subcommand::kCheck && options.input_log.empty() && options.compile_commands.empty())};
    llvm::SmallString<256> directory;
    if (const auto error{llvm::sys::fs::current_path(directory)}) {
        return Fail(llvm::errorCodeToError(error));
    }
    auto config{ResolveConfig(
        ConfigurationOptions(options, !options.dump_config && !uses_capture),
        ReadEnvironment,
        *llvm::vfs::getRealFileSystem(),
        directory)};
    if (!config) {
        return Fail(config.takeError());
    }
    if (options.dump_config) {
        DumpConfig(*config, llvm::outs());
        return kSatisfiedStatus;
    }
    if (invocation.has_command) {
        const auto status{Capture(invocation, options, *config)};
        if (status != kSatisfiedStatus || invocation.subcommand == Subcommand::kCapture) {
            return status;
        }
    }
    if (uses_capture) {
        config->jit_log.clear();
        config->compile_commands = CaptureDirectory(options);
        if (!llvm::sys::fs::exists(config->compile_commands + "/compile_commands.json")) {
            llvm::errs() << "error: '" << config->compile_commands
                         << "' has no compile_commands.json, run 'tt-kernel-lint capture -- COMMAND' first\n";
            return kFailureStatus;
        }
    }
    return Lint(options, *config, directory);
}
