#include "inspect.hpp"

#include <memory>
#include <string>
#include <utility>

#include "clang/AST/ASTConsumer.h"
#include "clang/AST/ASTDumperUtils.h"
#include "clang/Basic/Diagnostic.h"
#include "clang/Basic/DiagnosticOptions.h"
#include "clang/Basic/LangOptions.h"
#include "clang/Frontend/ASTConsumers.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/FrontendAction.h"
#include "clang/Frontend/FrontendActions.h"
#include "clang/Frontend/TextDiagnosticPrinter.h"
#include "clang/Lex/Preprocessor.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/ADT/IntrusiveRefCntPtr.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/VirtualFileSystem.h"

#include "ttkl/frontend.hpp"
#include "ttkl/sfpi_toolchain.hpp"
#include "ttkl/target_profile.hpp"
#include "ttkl/translator.hpp"

namespace tt::lint {
namespace {

class DiagnosticPrinter final : public clang::DiagnosticConsumer {
    clang::TextDiagnosticPrinter printer_;
    bool print_warnings_;

public:
    DiagnosticPrinter(clang::DiagnosticOptions* const options, const bool print_warnings) :
        printer_(llvm::errs(), options), print_warnings_(print_warnings) {}

    void BeginSourceFile(
        const clang::LangOptions& lang_options, const clang::Preprocessor* const preprocessor) override {
        printer_.BeginSourceFile(lang_options, preprocessor);
    }

    void EndSourceFile() override { printer_.EndSourceFile(); }

    void HandleDiagnostic(const clang::DiagnosticsEngine::Level level, const clang::Diagnostic& info) override {
        DiagnosticConsumer::HandleDiagnostic(level, info);
        if (level >= clang::DiagnosticsEngine::Error || print_warnings_) {
            printer_.HandleDiagnostic(level, info);
        }
    }
};

class AstDumpAction final : public clang::ASTFrontendAction {
    std::string filter_;

public:
    explicit AstDumpAction(std::string filter) : filter_(std::move(filter)) {}

    std::unique_ptr<clang::ASTConsumer> CreateASTConsumer(
        clang::CompilerInstance& /*instance*/, llvm::StringRef /*file*/) override {
        return clang::CreateASTDumper(
            nullptr,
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

public:
    explicit AstDumpActionFactory(std::string filter) : filter_(std::move(filter)) {}

    std::unique_ptr<clang::FrontendAction> create() override { return std::make_unique<AstDumpAction>(filter_); }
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

}  // namespace

llvm::Error InspectContext(const Context& context, const InspectOptions& options, llvm::raw_ostream& stream) {
    auto compiler{FindSfpiCompiler(context.command())};
    if (!compiler) {
        return compiler.takeError();
    }
    auto toolchain{
        SfpiToolchain::OpenForCompiler(*compiler, SfpiProfileFor(context.command()), *llvm::vfs::getRealFileSystem())};
    if (!toolchain) {
        return toolchain.takeError();
    }
    auto translation{TranslateSfpiCommand(context, *toolchain)};
    if (!translation) {
        return translation.takeError();
    }
    const auto& kernel{context.kernel()};
    stream << kernel.name << '/' << kernel.variant << ' ' << ThreadRoleName(kernel.role) << '\n';
    if (options.print_translation) {
        PrintTranslation(*translation, stream);
    }
    const llvm::IntrusiveRefCntPtr<clang::DiagnosticOptions> diagnostic_options{new clang::DiagnosticOptions()};
    diagnostic_options->ShowOptionNames = true;
    DiagnosticPrinter diagnostics{diagnostic_options.get(), options.show_warnings};
    const std::unique_ptr<clang::tooling::FrontendActionFactory> action{
        options.ast_dump_filter.empty() ? clang::tooling::newFrontendActionFactory<clang::SyntaxOnlyAction>()
                                        : std::make_unique<AstDumpActionFactory>(options.ast_dump_filter)};
    if (auto error{RunClangTool(translation->command, toolchain->overlays(), *action, &diagnostics)}) {
        return error;
    }
    stream << llvm::formatv(
        "  parsed: {0} errors, {1} warnings\n", diagnostics.getNumErrors(), diagnostics.getNumWarnings());
    return llvm::Error::success();
}

}  // namespace tt::lint
