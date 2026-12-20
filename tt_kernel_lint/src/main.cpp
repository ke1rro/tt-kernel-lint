#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/check/check_registry.hpp"
#include "ttkl/cli/config.hpp"
#include "ttkl/cli/live_capture.hpp"
#include "ttkl/cli/runner.hpp"

namespace {

namespace cl = llvm::cl;

enum class Subcommand : std::uint8_t {
    kDefault,
    kCapture,
    kCheck,
};

cl::OptionCategory tool_category{"ttkl options"};
cl::OptionCategory capture_category{"Capture options"};
cl::OptionCategory debug_category{"Debug options"};

cl::opt<std::string> jit_log_opt{
    "jit-log",
    cl::desc(
        "TT-Metal log written with TT_METAL_LOG_KERNELS_COMPILE_COMMANDS=1 and TT_LOGGER_LEVEL=info "
        "(fallback: TTKL_INPUT_LOG)"),
    cl::value_desc("file"),
    cl::cat(tool_category)};

cl::opt<std::string> compile_commands_opt{
    "compile-commands",
    cl::desc("Directory containing compile_commands.json or direct path to the JSON file"),
    cl::value_desc("path"),
    cl::cat(tool_category)};
cl::alias compile_commands_alias{
    "p",
    cl::desc("Alias for --compile-commands"),
    cl::aliasopt(compile_commands_opt),
    cl::NotHidden,
    cl::cat(tool_category)};

cl::list<std::string> source_files_opt{
    cl::Positional, cl::desc("[<file.cpp> ...]"), cl::ZeroOrMore, cl::cat(tool_category)};

cl::opt<std::string> kernel_opt{
    "kernel",
    cl::desc("Restrict to contexts of this kernel, as <name> or <name>/<variant>"),
    cl::value_desc("spec"),
    cl::cat(tool_category)};

cl::opt<std::string> role_opt{
    "role",
    cl::desc("Restrict to a single TRISC role: unpack, math, or pack"),
    cl::value_desc("role"),
    cl::cat(tool_category)};

cl::opt<std::string> checks_opt{
    "checks",
    cl::desc("Comma-separated glob filter enabling/disabling checks (prefix '-' disables; default: '*')"),
    cl::value_desc("globs"),
    cl::cat(tool_category)};

cl::opt<bool> list_checks_opt{
    "list-checks", cl::desc("Print enabled checks with descriptions and exit"), cl::cat(tool_category)};

cl::opt<std::string> warnings_as_errors_opt{
    "warnings-as-errors",
    cl::desc("Comma-separated glob filter promoting matching checks from warning to error"),
    cl::value_desc("globs"),
    cl::cat(tool_category)};

cl::opt<std::string> min_confidence_opt{
    "min-confidence",
    cl::desc("Minimum analysis confidence to report: possible or definite (default: possible)"),
    cl::value_desc("level"),
    cl::cat(tool_category)};

cl::opt<std::string> config_file_opt{
    "config-file",
    cl::desc("Load YAML configuration from an explicit path instead of auto-discovering .tt-kernel-lint.yaml"),
    cl::value_desc("path"),
    cl::cat(tool_category)};

cl::opt<bool> no_config_opt{"no-config", cl::desc("Ignore .tt-kernel-lint.yaml files"), cl::cat(tool_category)};

cl::opt<bool> dump_config_opt{
    "dump-config", cl::desc("Print effective configuration in YAML and exit"), cl::cat(tool_category)};

cl::opt<std::string> format_opt{
    "format",
    cl::desc("Diagnostic output format: text, json, or sarif (default: text)"),
    cl::value_desc("fmt"),
    cl::cat(tool_category)};

cl::opt<bool> quiet_opt{
    "quiet", cl::desc("Suppress progress and summary lines (diagnostics only)"), cl::cat(tool_category)};
cl::alias quiet_alias{
    "q", cl::desc("Alias for --quiet"), cl::aliasopt(quiet_opt), cl::NotHidden, cl::cat(tool_category)};

cl::opt<bool> show_clang_warnings_opt{
    "show-clang-warnings",
    cl::desc("Show Clang frontend warnings from kernel/SDK headers (hidden by default)"),
    cl::cat(tool_category)};
cl::alias legacy_warnings_alias{
    "warnings",
    cl::desc("Deprecated alias for --show-clang-warnings"),
    cl::aliasopt(show_clang_warnings_opt),
    cl::Hidden};

cl::opt<unsigned> jobs_opt{
    "jobs",
    cl::desc("Parallel worker count (1 = sequential, 0 = auto-detect CPUs; default: 1)"),
    cl::value_desc("N"),
    cl::init(1U),
    cl::cat(tool_category)};
cl::alias jobs_alias{"j", cl::desc("Alias for --jobs"), cl::aliasopt(jobs_opt), cl::NotHidden, cl::cat(tool_category)};

cl::opt<std::string> capture_dir_opt{
    "capture-dir",
    cl::desc("Directory for captured JIT artifacts (default: TTKL_CAPTURE_DIR or .ttkl-capture)"),
    cl::value_desc("dir"),
    cl::cat(capture_category)};
cl::alias capture_dir_alias{
    "o", cl::desc("Alias for --capture-dir"), cl::aliasopt(capture_dir_opt), cl::NotHidden, cl::cat(capture_category)};

cl::opt<bool> keep_going_opt{
    "keep-going",
    cl::desc("Continue verification and linting even if the captured command exits non-zero"),
    cl::cat(capture_category)};

cl::opt<bool> print_translation_opt{
    "print-translation",
    cl::desc("Print each translated Clang command and rationale for every flag/header change"),
    cl::cat(debug_category)};

cl::opt<std::string> ast_dump_filter_opt{
    "ast-dump-filter",
    cl::desc("Dump AST declarations whose qualified name contains this string"),
    cl::value_desc("str"),
    cl::cat(debug_category)};

[[nodiscard]] std::optional<std::string> ReadEnv(llvm::StringRef name) {
    const std::string key{name};
    if (const char* value = std::getenv(key.c_str()); value != nullptr && *value != '\0') {
        return std::string{value};
    }
    return std::nullopt;
}

[[nodiscard]] std::string ResolveCaptureDirectory() {
    if (!capture_dir_opt.empty()) {
        return capture_dir_opt.getValue();
    }
    if (const std::optional<std::string> from_env{ReadEnv(tt::lint::kCaptureDirEnvVar)}) {
        return *from_env;
    }
    return tt::lint::kDefaultCaptureDir.str();
}

[[nodiscard]] tt::lint::CliOptions BuildCliOptions(bool require_input) {
    tt::lint::CliOptions cli;
    if (checks_opt.getNumOccurrences() > 0) {
        cli.checks = checks_opt.getValue();
    }
    if (warnings_as_errors_opt.getNumOccurrences() > 0) {
        cli.warnings_as_errors = warnings_as_errors_opt.getValue();
    }
    if (min_confidence_opt.getNumOccurrences() > 0) {
        cli.min_confidence = min_confidence_opt.getValue();
    }
    if (format_opt.getNumOccurrences() > 0) {
        cli.format = format_opt.getValue();
    }
    if (quiet_opt.getNumOccurrences() > 0) {
        cli.quiet = quiet_opt.getValue();
    }
    if (show_clang_warnings_opt.getNumOccurrences() > 0) {
        cli.show_clang_warnings = show_clang_warnings_opt.getValue();
    }
    if (jobs_opt.getNumOccurrences() > 0) {
        cli.jobs = jobs_opt.getValue();
    }

    cli.jit_log = jit_log_opt.getValue();
    cli.compile_commands = compile_commands_opt.getValue();
    cli.source_files.assign(source_files_opt.begin(), source_files_opt.end());
    cli.kernel = kernel_opt.getValue();
    cli.role = role_opt.getValue();
    cli.config_file = config_file_opt.getValue();
    cli.no_config = no_config_opt.getValue();
    cli.print_translation = print_translation_opt.getValue();
    cli.ast_dump_filter = ast_dump_filter_opt.getValue();
    cli.require_input = require_input;
    return cli;
}

void PrintCaptureReport(const tt::lint::LiveCaptureResult& result, bool quiet, llvm::raw_ostream& err) {
    for (const std::string& warning : result.verification.warnings) {
        err << "warning: " << warning << "\n";
    }
    for (const std::string& error : result.verification.errors) {
        err << "error: " << error << "\n";
    }
    for (const tt::lint::ContextVerification& ctx : result.verification.contexts) {
        if (ctx.ok()) {
            continue;
        }
        const std::string label{tt::lint::FormatContextLabel(ctx.kernel)};
        if (!ctx.missing_files.empty()) {
            err << "error: " << label << ": missing captured file(s): " << llvm::join(ctx.missing_files, ", ") << "\n";
        }
        if (!ctx.translation_error.empty()) {
            err << "error: " << label << ": " << ctx.translation_error << "\n";
        }
    }
    if (!quiet) {
        err << llvm::formatv(
            "captured {0} compute context(s) ({1} skipped) via {2} into '{3}'\n",
            result.verification.contexts.size(),
            result.verification.skipped_commands,
            tt::lint::CaptureMethodName(result.method),
            result.capture_dir);
    }
}

[[nodiscard]] int PrintResolveError(llvm::Error error) {
    int exit_code{1};
    llvm::handleAllErrors(
        std::move(error),
        [&](const tt::lint::UsageError& usage_error) {
            llvm::errs() << "error: " << usage_error.message() << "\n";
            exit_code = 2;
        },
        [&](const llvm::ErrorInfoBase& other) {
            llvm::errs() << "error: " << other.message() << "\n";
            exit_code = 1;
        });
    return exit_code;
}

}  // namespace

int main(int argc, const char** argv) {
    const llvm::InitLLVM init{argc, argv};

    Subcommand subcommand{Subcommand::kDefault};
    std::vector<const char*> tool_argv;
    std::vector<std::string> child_command;
    bool saw_double_dash{false};

    if (argc > 0) {
        tool_argv.push_back(argv[0]);
    }
    for (int index{1}; index < argc; ++index) {
        const std::string_view arg{argv[index]};
        if (saw_double_dash) {
            child_command.emplace_back(arg);
            continue;
        }
        if (arg == "--") {
            saw_double_dash = true;
            continue;
        }
        if (index == 1 && arg == "capture") {
            subcommand = Subcommand::kCapture;
            continue;
        }
        if (index == 1 && arg == "check") {
            subcommand = Subcommand::kCheck;
            continue;
        }
        tool_argv.push_back(argv[index]);
    }

    llvm::cl::HideUnrelatedOptions({&tool_category, &capture_category, &debug_category});
    const bool parsed{llvm::cl::ParseCommandLineOptions(
        static_cast<int>(tool_argv.size()),
        tool_argv.data(),
        "Static analyzer for Tenstorrent TT-Metal compute kernels.\n\n"
        "Workflows:\n"
        "  ttkl capture [-o <dir>] -- <command> [args...]     Capture JIT commands and generated headers\n"
        "  ttkl check [--capture-dir <dir>] [options]         Lint a captured directory (default: .ttkl-capture)\n"
        "  ttkl [options] -- <command> [args...]              Capture and lint immediately in one step\n"
        "  ttkl --jit-log <file> | -p <path> [options]        Lint an existing JIT log or compile_commands.json\n",
        &llvm::errs())};
    if (!parsed) {
        return 2;
    }

    if (saw_double_dash && child_command.empty()) {
        llvm::errs() << "error: expected a command after '--'\n";
        return 2;
    }
    if (subcommand == Subcommand::kCapture && !saw_double_dash) {
        llvm::errs() << "error: 'ttkl capture' requires a command after '--'\n";
        return 2;
    }
    if (subcommand == Subcommand::kCheck && saw_double_dash) {
        llvm::errs() << "error: 'ttkl check' does not accept a command after '--'; use 'ttkl capture -- <cmd>' or "
                        "'ttkl -- <cmd>'\n";
        return 2;
    }
    if (subcommand == Subcommand::kCapture &&
        (!jit_log_opt.empty() || !compile_commands_opt.empty() || !source_files_opt.empty())) {
        llvm::errs() << "error: 'ttkl capture' does not accept --jit-log, -p/--compile-commands, or source file "
                        "filters\n";
        return 2;
    }
    if (saw_double_dash && (!jit_log_opt.empty() || !compile_commands_opt.empty())) {
        llvm::errs() << "error: cannot combine --jit-log or -p/--compile-commands with '-- <command>'\n";
        return 2;
    }
    if (!saw_double_dash && subcommand != Subcommand::kCapture && !capture_dir_opt.empty() &&
        (!jit_log_opt.empty() || !compile_commands_opt.empty())) {
        llvm::errs() << "error: cannot combine -o/--capture-dir with --jit-log or -p/--compile-commands\n";
        return 2;
    }

    llvm::SmallString<256> cwd;
    if (llvm::sys::fs::current_path(cwd)) {
        cwd.clear();
    }

    const bool is_live_capture{subcommand == Subcommand::kCapture || saw_double_dash};
    const bool is_query_mode{list_checks_opt.getValue() || dump_config_opt.getValue()};

    if (subcommand == Subcommand::kCapture) {
        tt::lint::LiveCaptureOptions capture_opts;
        capture_opts.output_dir = ResolveCaptureDirectory();
        capture_opts.command = std::move(child_command);
        if (const std::optional<std::string> shim{tt::lint::FindCaptureShim(argc > 0 ? argv[0] : "")}) {
            capture_opts.shim_executable = *shim;
        }
        capture_opts.keep_going = keep_going_opt.getValue();
        capture_opts.tee_to_terminal = !quiet_opt.getValue();

        llvm::Expected<tt::lint::LiveCaptureResult> result{
            tt::lint::RunLiveCapture(capture_opts, llvm::outs(), llvm::errs())};
        if (!result) {
            llvm::errs() << "error: " << llvm::toString(result.takeError()) << "\n";
            return 1;
        }
        PrintCaptureReport(*result, quiet_opt.getValue(), llvm::errs());
        if (result->child_exit_code != 0 && !capture_opts.keep_going) {
            llvm::errs() << "error: captured command exited with status " << result->child_exit_code << "\n";
            return result->child_exit_code;
        }
        return result->verification.ok() ? 0 : 1;
    }

    tt::lint::CliOptions cli{BuildCliOptions(!is_query_mode && !is_live_capture)};
    const bool check_uses_capture_dir{
        subcommand == Subcommand::kCheck && cli.jit_log.empty() && cli.compile_commands.empty()};
    if (check_uses_capture_dir) {
        cli.compile_commands = ResolveCaptureDirectory();
    } else if (!saw_double_dash && !capture_dir_opt.empty()) {
        cli.compile_commands = capture_dir_opt.getValue();
    }

    llvm::Expected<tt::lint::LintConfig> config{
        tt::lint::ResolveConfig(cli, &ReadEnv, *llvm::vfs::getRealFileSystem(), cwd)};
    if (!config) {
        return PrintResolveError(config.takeError());
    }

    if (dump_config_opt) {
        tt::lint::DumpConfig(*config, llvm::outs());
        return 0;
    }

    const tt::lint::CheckRegistry registry{tt::lint::CheckRegistry::CreateDefault()};
    const tt::lint::GlobList resolved_checks{llvm::cantFail(tt::lint::GlobList::Parse(config->checks))};
    if (list_checks_opt) {
        const std::vector<tt::lint::CheckInfo> enabled{registry.EnabledChecks(resolved_checks)};
        for (const tt::lint::CheckInfo& info : enabled) {
            llvm::outs() << "  " << info.name << " - " << info.description << "\n";
        }
        return 0;
    }

    if (check_uses_capture_dir) {
        llvm::SmallString<256> db_path{config->compile_commands};
        llvm::sys::path::append(db_path, "compile_commands.json");
        if (!llvm::sys::fs::exists(db_path)) {
            llvm::errs() << "error: capture directory '" << config->compile_commands
                         << "' does not contain 'compile_commands.json'; run 'ttkl capture -- <command>' first\n";
            return 1;
        }
    }

    if (saw_double_dash) {
        if (config->ast_dump_filter.empty() && !registry.AllChecks().empty() &&
            registry.EnabledChecks(resolved_checks).empty()) {
            llvm::errs() << "error: no checks enabled by '--checks=" << config->checks << "'\n";
            return 2;
        }
        tt::lint::LiveCaptureOptions capture_opts;
        capture_opts.output_dir = ResolveCaptureDirectory();
        capture_opts.command = std::move(child_command);
        if (const std::optional<std::string> shim{tt::lint::FindCaptureShim(argc > 0 ? argv[0] : "")}) {
            capture_opts.shim_executable = *shim;
        }
        capture_opts.keep_going = keep_going_opt.getValue();
        capture_opts.tee_to_terminal = !config->quiet;

        llvm::raw_ostream& child_stream{config->format == tt::lint::OutputFormat::kText ? llvm::outs() : llvm::errs()};
        llvm::Expected<tt::lint::LiveCaptureResult> capture{
            tt::lint::RunLiveCapture(capture_opts, child_stream, llvm::errs())};
        if (!capture) {
            llvm::errs() << "error: " << llvm::toString(capture.takeError()) << "\n";
            return 1;
        }
        PrintCaptureReport(*capture, config->quiet, llvm::errs());
        if (capture->child_exit_code != 0 && !capture_opts.keep_going) {
            llvm::errs() << "error: captured command exited with status " << capture->child_exit_code << "\n";
            return capture->child_exit_code;
        }
        if (!capture->verification.ok()) {
            return 1;
        }
        config->jit_log.clear();
        config->compile_commands = capture->capture_dir;
    }

    return tt::lint::RunLinter(*config, registry, llvm::outs(), llvm::errs(), cwd);
}
