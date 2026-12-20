#include "ttkl/cli/runner.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "clang/AST/ASTConsumer.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclBase.h"
#include "clang/AST/DeclCXX.h"
#include "clang/Basic/Diagnostic.h"
#include "clang/Basic/DiagnosticOptions.h"
#include "clang/Basic/IdentifierTable.h"
#include "clang/Basic/LangOptions.h"
#include "clang/Basic/SourceLocation.h"
#include "clang/Basic/SourceManager.h"
#include "clang/Frontend/ASTConsumers.h"
#include "clang/Frontend/ASTUnit.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/FrontendAction.h"
#include "clang/Frontend/TextDiagnosticPrinter.h"
#include "clang/Lex/Preprocessor.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/ADT/IntrusiveRefCntPtr.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/capture.hpp"
#include "ttkl/check/check.hpp"
#include "ttkl/check/check_registry.hpp"
#include "ttkl/cli/config.hpp"
#include "ttkl/cli/diagnostic_reporter.hpp"
#include "ttkl/compilation_ctx.hpp"
#include "ttkl/frontend.hpp"
#include "ttkl/sfpi_toolchain.hpp"
#include "ttkl/target_profile.hpp"
#include "ttkl/translator.hpp"

namespace tt::lint {
namespace {

constexpr auto kLeakingEnvironment = std::to_array<const char*>({"CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH"});

class DiagnosticPrinter final : public clang::DiagnosticConsumer {
    clang::TextDiagnosticPrinter printer_;
    bool print_warnings_;
    bool last_printed_{false};

public:
    DiagnosticPrinter(llvm::raw_ostream& stream, clang::DiagnosticOptions* options, bool print_warnings) :
        printer_(stream, options), print_warnings_(print_warnings) {}

    void BeginSourceFile(const clang::LangOptions& lang_options, const clang::Preprocessor* preprocessor) override {
        printer_.BeginSourceFile(lang_options, preprocessor);
    }

    void EndSourceFile() override { printer_.EndSourceFile(); }

    void HandleDiagnostic(clang::DiagnosticsEngine::Level level, const clang::Diagnostic& info) override {
        DiagnosticConsumer::HandleDiagnostic(level, info);
        if (level == clang::DiagnosticsEngine::Note) {
            if (last_printed_ || print_warnings_) {
                printer_.HandleDiagnostic(level, info);
            }
            return;
        }
        last_printed_ = level >= clang::DiagnosticsEngine::Error || print_warnings_;
        if (last_printed_) {
            printer_.HandleDiagnostic(level, info);
        }
    }
};

class ForwardingOStream final : public llvm::raw_ostream {
    llvm::raw_ostream* target_;

    void write_impl(const char* ptr, std::size_t size) override { target_->write(ptr, size); }
    [[nodiscard]] std::uint64_t current_pos() const override { return target_->tell(); }

public:
    explicit ForwardingOStream(llvm::raw_ostream& target) : llvm::raw_ostream(/*unbuffered=*/true), target_(&target) {}
};

class AstDumpAction final : public clang::ASTFrontendAction {
    std::string filter_;
    llvm::raw_ostream* stream_;

public:
    AstDumpAction(std::string filter, llvm::raw_ostream& stream) : filter_(std::move(filter)), stream_(&stream) {}

    std::unique_ptr<clang::ASTConsumer> CreateASTConsumer(
        clang::CompilerInstance& /*instance*/, llvm::StringRef /*file*/) override {
        return clang::CreateASTDumper(
            std::make_unique<ForwardingOStream>(*stream_),
            filter_,
            /*DumpDecls=*/true,
            /*Deserialize=*/false,
            /*DumpLookups=*/false,
            /*DumpDeclTypes=*/false,
            clang::ADOF_Default);
    }
};

class AstDumpActionFactory final : public clang::tooling::FrontendActionFactory {
    std::string filter_;
    llvm::raw_ostream* stream_;

public:
    AstDumpActionFactory(std::string filter, llvm::raw_ostream& stream) :
        filter_(std::move(filter)), stream_(&stream) {}

    std::unique_ptr<clang::FrontendAction> create() override {
        return std::make_unique<AstDumpAction>(filter_, *stream_);
    }
};

class ToolchainCache {
    std::map<std::string, SfpiToolchain, std::less<>> toolchains_;
    std::set<std::string, std::less<>> rejected_;

public:
    [[nodiscard]] llvm::Expected<const SfpiToolchain&> Get(std::string_view compiler) {
        if (const auto found = toolchains_.find(compiler); found != toolchains_.end()) {
            return found->second;
        }
        if (rejected_.contains(compiler)) {
            return llvm::createStringError(
                llvm::inconvertibleErrorCode(),
                llvm::Twine{"the SFPI toolchain of '"} + compiler + "' was rejected above");
        }
        llvm::Expected<SfpiToolchain> toolchain{
            SfpiToolchain::OpenForCompiler(compiler, WormholeSfpiProfile(), *llvm::vfs::getRealFileSystem())};
        if (!toolchain) {
            rejected_.emplace(compiler);
            return toolchain.takeError();
        }
        return toolchains_.emplace(std::string{compiler}, std::move(*toolchain)).first->second;
    }
};

void PrintTranslation(const TranslationResult& translation, llvm::raw_ostream& stream) {
    stream << "  directory: " << translation.command.directory << "\n  command:";
    for (const std::string& argument : translation.command.arguments) {
        stream << " " << argument;
    }
    stream << "\n";
    for (const auto& [original, translated, reason, kind] : translation.notes) {
        switch (kind) {
            case NoteKind::kAdded: stream << "  + " << translated; break;
            case NoteKind::kRemoved: stream << "  - " << original; break;
            case NoteKind::kReplaced: stream << "  ~ " << original << " -> " << translated; break;
            case NoteKind::kPatchedHeader: stream << "  ! " << original << " (patched in memory)"; break;
        }
        stream << "\n      " << reason << "\n";
    }
}

[[nodiscard]] const clang::FunctionDecl* FindKernelMainDecl(const clang::DeclContext& decl_context) {
    for (const clang::Decl* decl : decl_context.decls()) {
        if (const auto* func = llvm::dyn_cast<clang::FunctionDecl>(decl)) {
            const clang::IdentifierInfo* identifier{func->getIdentifier()};
            if (!func->isInvalidDecl() && func->isThisDeclarationADefinition() && identifier != nullptr) {
                const llvm::StringRef name{identifier->getName()};
                if (name == "kernel_main" || name == "unpack_main" || name == "math_main" || name == "pack_main") {
                    return func;
                }
            }
            continue;
        }
        if (const auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(decl)) {
            if (const clang::FunctionDecl* found = FindKernelMainDecl(*ns)) {
                return found;
            }
            continue;
        }
        if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(decl)) {
            if (const clang::FunctionDecl* found = FindKernelMainDecl(*linkage)) {
                return found;
            }
        }
    }
    return nullptr;
}

[[nodiscard]] std::string ResolveWorkingDirectory(llvm::StringRef working_directory) {
    if (!working_directory.empty()) {
        return working_directory.str();
    }
    llvm::SmallString<256> cwd;
    if (!llvm::sys::fs::current_path(cwd)) {
        return std::string{cwd};
    }
    return {};
}

[[nodiscard]] bool MatchesAnySourceFile(
    const Context& context,
    const std::optional<std::string>& kernel_main_file,
    const LintConfig& config,
    llvm::StringRef working_directory) {
    if (config.source_files.empty()) {
        return true;
    }
    if (MatchesSourceFilter(
            context.command().source_file, context.command().directory, config.source_files, working_directory)) {
        return true;
    }
    return kernel_main_file.has_value() &&
           MatchesSourceFilter(*kernel_main_file, context.command().directory, config.source_files, working_directory);
}

[[nodiscard]] bool ShouldSkipBeforeParse(
    const Context& context, const LintConfig& config, llvm::StringRef working_directory) {
    if (config.source_files.empty()) {
        return false;
    }
    if (MatchesSourceFilter(
            context.command().source_file, context.command().directory, config.source_files, working_directory)) {
        return false;
    }
    const std::optional<TriscWrapperInfo> wrapper{InspectTriscWrapper(context)};
    if (!wrapper || wrapper->kernel_source.empty()) {
        return false;
    }
    const llvm::StringRef kernel_root{llvm::sys::path::parent_path(context.command().directory)};
    return !MatchesSourceFilter(wrapper->kernel_source, kernel_root, config.source_files, working_directory);
}

struct PreparedContext {
    const Context* context{nullptr};
    const SfpiToolchain* toolchain{nullptr};
    std::string toolchain_error;
};

struct ContextRunResult {
    std::string label;
    std::string translation_output;
    std::string clang_stderr;
    std::vector<std::string> errors;
    std::vector<Diagnostic> diagnostics;
    bool analyzed{false};
    bool failed{false};
};

[[nodiscard]] ContextRunResult AnalyzePreparedContext(
    const PreparedContext& prepared,
    const LintConfig& config,
    const GlobList& checks_glob,
    std::span<const LintCheck* const> enabled_providers,
    llvm::StringRef resolved_cwd,
    const RunnerHooks& hooks) {
    const Context& context{*prepared.context};
    ContextRunResult result;
    result.label = FormatContextLabel(context.kernel());

    llvm::raw_string_ostream clang_err_stream{result.clang_stderr};
    ParsedContext parsed;

    if (hooks.parse_context) {
        llvm::Expected<ParsedContext> custom_parsed{
            hooks.parse_context(context, config.show_clang_warnings, clang_err_stream)};
        if (!custom_parsed) {
            result.errors.push_back(
                llvm::formatv("error: {0}: {1}\n", result.label, llvm::toString(custom_parsed.takeError())).str());
            result.failed = true;
            return result;
        }
        parsed = std::move(*custom_parsed);
    } else {
        if (!prepared.toolchain_error.empty() || prepared.toolchain == nullptr) {
            result.errors.push_back(llvm::formatv("error: {0}: {1}\n", result.label, prepared.toolchain_error).str());
            result.failed = true;
            return result;
        }
        llvm::Expected<TranslationResult> translation{TranslateSfpiCommand(context, *prepared.toolchain)};
        if (!translation) {
            result.errors.push_back(llvm::formatv("error: {0}\n", llvm::toString(translation.takeError())).str());
            result.failed = true;
            return result;
        }
        if (config.print_translation) {
            llvm::raw_string_ostream trans_stream{result.translation_output};
            trans_stream << result.label << "\n";
            PrintTranslation(*translation, trans_stream);
        }

        const llvm::IntrusiveRefCntPtr<clang::DiagnosticOptions> diagnostic_options{new clang::DiagnosticOptions()};
        diagnostic_options->ShowOptionNames = true;
        DiagnosticPrinter clang_diagnostics{clang_err_stream, diagnostic_options.get(), config.show_clang_warnings};

        llvm::Expected<std::unique_ptr<clang::ASTUnit>> ast{
            BuildAst(translation->command, prepared.toolchain->overlays(), &clang_diagnostics)};
        if (!ast) {
            result.errors.push_back(
                llvm::formatv("error: {0}: {1}\n", result.label, llvm::toString(ast.takeError())).str());
            result.failed = true;
            return result;
        }
        parsed = ParsedContext{std::move(*ast), clang_diagnostics.getNumErrors(), clang_diagnostics.getNumWarnings()};
    }

    if (!parsed.ast || parsed.clang_errors > 0) {
        result.errors.push_back(
            llvm::formatv(
                "error: {0}: Clang reported {1} error(s); skipping checks\n", result.label, parsed.clang_errors)
                .str());
        result.failed = true;
        return result;
    }

    clang::ASTContext& ast_context{parsed.ast->getASTContext()};
    const std::optional<std::string> kernel_main_file{FindKernelMainFile(ast_context)};
    if (!MatchesAnySourceFile(context, kernel_main_file, config, resolved_cwd)) {
        return result;
    }

    result.analyzed = true;
    const CheckContext check_context{context};
    for (const LintCheck* provider : enabled_providers) {
        std::vector<Diagnostic> produced;
        if (llvm::Error check_error = provider->Run(ast_context, check_context, produced)) {
            result.errors.push_back(
                llvm::formatv("error: {0}: {1}\n", result.label, llvm::toString(std::move(check_error))).str());
            result.failed = true;
            continue;
        }
        for (Diagnostic& diag : produced) {
            if (checks_glob.Contains(diag.check_name)) {
                result.diagnostics.push_back(std::move(diag));
            }
        }
    }
    return result;
}

void FlushContextResult(
    ContextRunResult& result,
    llvm::raw_ostream& debug_stream,
    llvm::raw_ostream& err,
    DiagnosticReporter& reporter,
    RunSummary& summary) {
    if (!result.translation_output.empty()) {
        debug_stream << result.translation_output;
    }
    if (!result.clang_stderr.empty()) {
        err << result.clang_stderr;
    }
    for (const std::string& error_line : result.errors) {
        err << error_line;
    }
    if (result.analyzed) {
        ++summary.analyzed;
    }
    if (result.failed) {
        ++summary.failed;
    }
    for (Diagnostic& diag : result.diagnostics) {
        reporter.Add(std::move(diag), result.label);
    }
}

[[nodiscard]] std::size_t ResolveWorkerCount(const LintConfig& config, std::size_t context_count) noexcept {
    if (context_count <= 1U || !config.ast_dump_filter.empty()) {
        return 1U;
    }
    const std::uint32_t requested{
        config.jobs == 0U ? std::max<std::uint32_t>(1U, std::thread::hardware_concurrency()) : config.jobs};
    return std::min<std::size_t>(static_cast<std::size_t>(requested), context_count);
}

void RenderDiagnostics(
    const LintConfig& config,
    std::span<const ReportedDiagnostic> diagnostics,
    std::span<const CheckInfo> enabled_checks,
    const RunSummary& summary,
    llvm::raw_ostream& out) {
    switch (config.format) {
        case OutputFormat::kText: RenderText(diagnostics, out); break;
        case OutputFormat::kJson: RenderJson(diagnostics, summary, out); break;
        case OutputFormat::kSarif: RenderSarif(diagnostics, enabled_checks, out); break;
    }
}

}  // namespace

std::string FormatContextLabel(const KernelId& kernel) {
    std::string label{kernel.name};
    if (!kernel.variant.empty()) {
        label += "/";
        label += kernel.variant;
    }
    label += " ";
    label += ThreadRoleName(kernel.role);
    return label;
}

std::optional<std::string> FindKernelMainFile(clang::ASTContext& ast) {
    const clang::FunctionDecl* kernel_main{FindKernelMainDecl(*ast.getTranslationUnitDecl())};
    if (kernel_main == nullptr) {
        return std::nullopt;
    }
    const clang::SourceManager& source_manager{ast.getSourceManager()};
    const clang::SourceLocation expansion{source_manager.getExpansionLoc(kernel_main->getLocation())};
    const clang::PresumedLoc presumed{source_manager.getPresumedLoc(expansion)};
    if (presumed.isInvalid() || presumed.getFilename() == nullptr) {
        return std::nullopt;
    }
    return std::string{presumed.getFilename()};
}

int RunLinter(
    const LintConfig& config,
    const CheckRegistry& registry,
    llvm::raw_ostream& out,
    llvm::raw_ostream& err,
    llvm::StringRef working_directory,
    const RunnerHooks& hooks) {
    llvm::Expected<GlobList> checks_glob{GlobList::Parse(config.checks)};
    if (!checks_glob) {
        err << "error: invalid --checks value: " << llvm::toString(checks_glob.takeError()) << "\n";
        return 2;
    }
    llvm::Expected<GlobList> werror_glob{GlobList::Parse(config.warnings_as_errors)};
    if (!werror_glob) {
        err << "error: invalid --warnings-as-errors value: " << llvm::toString(werror_glob.takeError()) << "\n";
        return 2;
    }

    const std::vector<CheckInfo> all_checks{registry.AllChecks()};
    const std::vector<CheckInfo> enabled_checks{registry.EnabledChecks(*checks_glob)};
    const std::vector<const LintCheck*> enabled_providers{registry.EnabledProviders(*checks_glob)};
    if (config.ast_dump_filter.empty() && !all_checks.empty() && enabled_checks.empty()) {
        err << "error: no checks enabled by '--checks=" << config.checks << "'\n";
        return 2;
    }

    if (!hooks.parse_context && !config.quiet) {
        for (const char* variable : kLeakingEnvironment) {
            if (const char* value = std::getenv(variable); value != nullptr && *value != '\0') {
                err << "warning: " << variable << " is set, the Clang driver appends it to every include path\n";
            }
        }
    }

    const CaptureFormat capture_format{
        !config.jit_log.empty() ? CaptureFormat::kJitLog : CaptureFormat::kCompileCommands};
    const llvm::StringRef capture_path{!config.jit_log.empty() ? config.jit_log : config.compile_commands};
    const CaptureFilter filter{config.kernel, config.role};

    llvm::Expected<CaptureResult> capture{
        hooks.load_capture ? hooks.load_capture(capture_format, capture_path, filter)
                           : LoadCapture(capture_format, capture_path, filter)};
    if (!capture) {
        err << "error: " << llvm::toString(capture.takeError()) << "\n";
        return 1;
    }

    RunSummary summary;
    summary.contexts = capture->contexts.size();
    summary.skipped_commands = capture->skipped;
    summary.failed = capture->errors.size();
    for (const std::string& capture_error : capture->errors) {
        err << "error: " << capture_error << "\n";
    }

    if (capture->contexts.empty()) {
        err << "error: no compute kernel context matches the input and the filters\n";
        return 1;
    }

    const std::string resolved_cwd{ResolveWorkingDirectory(working_directory)};
    llvm::raw_ostream& debug_stream{config.format == OutputFormat::kText ? out : err};

    std::vector<const Context*> selected_contexts;
    selected_contexts.reserve(capture->contexts.size());
    for (const Context& context : capture->contexts) {
        if (!ShouldSkipBeforeParse(context, config, resolved_cwd)) {
            selected_contexts.push_back(&context);
        }
    }

    ToolchainCache toolchains;
    std::vector<PreparedContext> prepared;
    prepared.reserve(selected_contexts.size());
    for (const Context* context : selected_contexts) {
        PreparedContext entry{context, nullptr, {}};
        if (!hooks.parse_context) {
            llvm::Expected<std::string_view> compiler{FindSfpiCompiler(context->command())};
            llvm::Expected<const SfpiToolchain&> toolchain{
                compiler ? toolchains.Get(*compiler) : llvm::Expected<const SfpiToolchain&>{compiler.takeError()}};
            if (!toolchain) {
                entry.toolchain_error = llvm::toString(toolchain.takeError());
            } else {
                entry.toolchain = &*toolchain;
            }
        }
        prepared.push_back(std::move(entry));
    }

    DiagnosticReporter reporter{std::move(*werror_glob), config.min_confidence};

    if (!config.ast_dump_filter.empty()) {
        const llvm::IntrusiveRefCntPtr<clang::DiagnosticOptions> diagnostic_options{new clang::DiagnosticOptions()};
        diagnostic_options->ShowOptionNames = true;
        DiagnosticPrinter clang_diagnostics{err, diagnostic_options.get(), config.show_clang_warnings};

        for (std::size_t index{0}; index < prepared.size(); ++index) {
            const PreparedContext& entry{prepared[index]};
            const Context& context{*entry.context};
            const std::string label{FormatContextLabel(context.kernel())};
            if (!config.quiet) {
                err << llvm::formatv("[{0}/{1}] {2}\n", index + 1, prepared.size(), label);
            }
            if (!entry.toolchain_error.empty() || entry.toolchain == nullptr) {
                err << "error: " << label << ": " << entry.toolchain_error << "\n";
                ++summary.failed;
                continue;
            }
            llvm::Expected<TranslationResult> translation{TranslateSfpiCommand(context, *entry.toolchain)};
            if (!translation) {
                err << "error: " << llvm::toString(translation.takeError()) << "\n";
                ++summary.failed;
                continue;
            }
            if (config.print_translation) {
                debug_stream << label << "\n";
                PrintTranslation(*translation, debug_stream);
            }
            clang_diagnostics.clear();
            AstDumpActionFactory dump_factory{config.ast_dump_filter, debug_stream};
            if (llvm::Error dump_error =
                    RunClangTool(translation->command, entry.toolchain->overlays(), dump_factory, &clang_diagnostics)) {
                err << "error: " << label << ": " << llvm::toString(std::move(dump_error)) << "\n";
                ++summary.failed;
            } else {
                ++summary.analyzed;
            }
        }
    } else {
        const std::size_t worker_count{ResolveWorkerCount(config, prepared.size())};
        if (worker_count <= 1U) {
            for (std::size_t index{0}; index < prepared.size(); ++index) {
                const std::string label{FormatContextLabel(prepared[index].context->kernel())};
                if (!config.quiet) {
                    err << llvm::formatv("[{0}/{1}] {2}\n", index + 1, prepared.size(), label);
                }
                ContextRunResult result{AnalyzePreparedContext(
                    prepared[index], config, *checks_glob, enabled_providers, resolved_cwd, hooks)};
                FlushContextResult(result, debug_stream, err, reporter, summary);
            }
        } else {
            std::vector<ContextRunResult> results(prepared.size());
            std::atomic<std::size_t> next_index{0};
            std::atomic<std::size_t> completed{0};
            std::mutex progress_mutex;

            const auto worker = [&]() {
                while (true) {
                    const std::size_t index{next_index.fetch_add(1U, std::memory_order_relaxed)};
                    if (index >= prepared.size()) {
                        break;
                    }
                    results[index] = AnalyzePreparedContext(
                        prepared[index], config, *checks_glob, enabled_providers, resolved_cwd, hooks);
                    if (!config.quiet) {
                        const std::size_t done{completed.fetch_add(1U, std::memory_order_relaxed) + 1U};
                        const std::scoped_lock lock{progress_mutex};
                        err << llvm::formatv("[{0}/{1}] {2}\n", done, prepared.size(), results[index].label);
                    }
                }
            };

            std::vector<std::thread> threads;
            threads.reserve(worker_count - 1U);
            for (std::size_t i{1U}; i < worker_count; ++i) {
                threads.emplace_back(worker);
            }
            worker();
            for (std::thread& thread : threads) {
                thread.join();
            }

            for (ContextRunResult& result : results) {
                FlushContextResult(result, debug_stream, err, reporter, summary);
            }
        }
    }

    if (!config.source_files.empty() && summary.analyzed == 0 && (summary.failed == 0 || prepared.empty())) {
        err << "error: no compute kernel context matches the source file filter(s)\n";
        ++summary.failed;
    }

    const std::vector<ReportedDiagnostic> diagnostics{reporter.Finalize()};
    for (const ReportedDiagnostic& item : diagnostics) {
        if (item.level == DiagnosticLevel::kError) {
            ++summary.errors;
        } else {
            ++summary.warnings;
        }
    }

    if (config.ast_dump_filter.empty()) {
        RenderDiagnostics(config, diagnostics, enabled_checks, summary, out);
    }

    if (!config.quiet) {
        err << llvm::formatv(
            "{0} context(s) analyzed, {1} command(s) skipped, {2} failed: {3} warning(s), {4} error(s)\n",
            summary.analyzed,
            summary.skipped_commands,
            summary.failed,
            summary.warnings,
            summary.errors);
    }

    return (summary.failed > 0 || summary.errors > 0) ? 1 : 0;
}

}  // namespace tt::lint
