#include "lowering.hpp"

#include "dialect.hpp"
#include "profiles.hpp"

#include <atomic>
#include <chrono>
#include <utility>
#include <vector>

#include "clang/CodeGen/CodeGenAction.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/Demangle/Demangle.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Transforms/IPO/AlwaysInliner.h"
#include "llvm/Transforms/IPO/GlobalDCE.h"
#include "llvm/Transforms/IPO/Internalize.h"
#include "llvm/Transforms/Scalar/SimplifyCFG.h"
#include "llvm/Transforms/Utils/CallPromotionUtils.h"
#include "llvm/Transforms/Utils/Mem2Reg.h"

#include "ttkl/frontend.hpp"
#include "ttkl/sfpi_toolchain.hpp"
#include "ttkl/translator.hpp"

namespace ttc {
namespace {

using Clock = std::chrono::steady_clock;

Clock::time_point FencedNow() {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    const auto now{Clock::now()};
    std::atomic_thread_fence(std::memory_order_seq_cst);
    return now;
}

double Since(const Clock::time_point start) { return std::chrono::duration<double>(FencedNow() - start).count(); }

class ModuleFactory final : public clang::tooling::FrontendActionFactory {
    llvm::LLVMContext& context_;
    std::unique_ptr<llvm::Module>& module_;

    class Action final : public clang::EmitLLVMOnlyAction {
        std::unique_ptr<llvm::Module>& module_;

    public:
        Action(llvm::LLVMContext& context, std::unique_ptr<llvm::Module>& module) :
            clang::EmitLLVMOnlyAction(&context), module_(module) {}
        void EndSourceFileAction() override {
            clang::EmitLLVMOnlyAction::EndSourceFileAction();
            module_ = takeModule();
        }
    };

public:
    ModuleFactory(llvm::LLVMContext& context, std::unique_ptr<llvm::Module>& module) :
        context_(context), module_(module) {}
    std::unique_ptr<clang::FrontendAction> create() override { return std::make_unique<Action>(context_, module_); }
};

void NarrowMemoryEffects(llvm::Module& module) {
    const auto effects{llvm::MemoryEffects::inaccessibleMemOnly()};
    for (auto& function : module) {
        if (function.isDeclaration() &&
            llvm::demangle(function.getName()).find("ttc::lowered::") != std::string::npos) {
            function.setMemoryEffects(effects);
            function.addFnAttr(llvm::Attribute::WillReturn);
            function.setDoesNotThrow();
        }
        for (auto& block : function) {
            for (auto& instruction : block) {
                auto* const call{llvm::dyn_cast<llvm::CallInst>(&instruction)};
                if (call == nullptr || !call->isInlineAsm()) {
                    continue;
                }
                const auto& code{*llvm::cast<llvm::InlineAsm>(call->getCalledOperand())};
                const bool touches_memory{
                    code.getConstraintString().find("{memory}") != std::string::npos ||
                    llvm::any_of(
                        call->args(), [](const auto& argument) { return argument->getType()->isPointerTy(); })};
                if (code.hasSideEffects() && !touches_memory) {
                    call->setMemoryEffects(effects);
                }
            }
        }
    }
}

/** Turns a call through `select condition, f, g` into a branch between two direct calls. */
void ResolveFunctionChoices(llvm::Module& module) {
    std::vector<llvm::CallBase*> calls;
    for (auto& function : module) {
        for (auto& block : function) {
            for (auto& instruction : block) {
                auto* const call{llvm::dyn_cast<llvm::CallInst>(&instruction)};
                const auto* const choice{
                    call != nullptr ? llvm::dyn_cast<llvm::SelectInst>(call->getCalledOperand()) : nullptr};
                if (choice != nullptr && llvm::isa<llvm::Function>(choice->getTrueValue()) &&
                    llvm::isa<llvm::Function>(choice->getFalseValue())) {
                    calls.push_back(call);
                }
            }
        }
    }
    for (auto* const call : calls) {
        auto* const choice{llvm::cast<llvm::SelectInst>(call->getCalledOperand())};
        auto* const first{llvm::cast<llvm::Function>(choice->getTrueValue())};
        auto* const second{llvm::cast<llvm::Function>(choice->getFalseValue())};
        if (llvm::isLegalToPromote(*call, first) && llvm::isLegalToPromote(*call, second)) {
            llvm::promoteCallWithIfThenElse(*call, first);
            llvm::promoteCall(*call, second);
        }
    }
}

bool IsPlainAccess(const llvm::User& user, const llvm::GlobalVariable& variable, const llvm::Function& entry) {
    if (const auto* const load{llvm::dyn_cast<llvm::LoadInst>(&user)}) {
        return load->getFunction() == &entry && !load->isVolatile() && load->getType() == variable.getValueType();
    }
    const auto* const store{llvm::dyn_cast<llvm::StoreInst>(&user)};
    return store != nullptr && store->getFunction() == &entry && !store->isVolatile() &&
           store->getPointerOperand() == &variable && store->getValueOperand() != &variable &&
           store->getValueOperand()->getType() == variable.getValueType();
}

/** The loader rewrites initialized data before every launch, so a private scalar behaves like a local of `entry`. */
void PromotePrivateScalars(llvm::Module& module, llvm::Function& entry) {
    std::vector<llvm::GlobalVariable*> scalars;
    for (auto& variable : module.globals()) {
        if (variable.hasLocalLinkage() && variable.hasInitializer() && !variable.isConstant() &&
            variable.getValueType()->isSingleValueType() &&
            llvm::all_of(variable.users(), [&](const llvm::User* const user) {
                return IsPlainAccess(*user, variable, entry);
            })) {
            scalars.push_back(&variable);
        }
    }
    llvm::IRBuilder<> builder{&entry.getEntryBlock(), entry.getEntryBlock().getFirstInsertionPt()};
    for (auto* const scalar : scalars) {
        auto* const local{builder.CreateAlloca(scalar->getValueType())};
        builder.CreateStore(scalar->getInitializer(), local);
        scalar->replaceAllUsesWith(local);
        scalar->eraseFromParent();
    }
}

void InlineEverything(llvm::Module& module) {
    NarrowMemoryEffects(module);
    for (auto& function : module) {
        if (function.isDeclaration()) {
            continue;
        }
        function.removeFnAttr(llvm::Attribute::NoInline);
        function.removeFnAttr(llvm::Attribute::OptimizeNone);
        function.removeFnAttr(llvm::Attribute::MinSize);
        function.removeFnAttr(llvm::Attribute::OptimizeForSize);
        if (function.getName() != "_start") {
            function.addFnAttr(llvm::Attribute::AlwaysInline);
        }
    }
    llvm::LoopAnalysisManager loop_analyses;
    llvm::FunctionAnalysisManager function_analyses;
    llvm::CGSCCAnalysisManager component_analyses;
    llvm::ModuleAnalysisManager module_analyses;
    llvm::PipelineTuningOptions tuning;
    tuning.LoopVectorization = false;
    tuning.SLPVectorization = false;
    tuning.LoopUnrolling = false;
    llvm::PassBuilder builder{nullptr, tuning};
    builder.registerModuleAnalyses(module_analyses);
    builder.registerCGSCCAnalyses(component_analyses);
    builder.registerFunctionAnalyses(function_analyses);
    builder.registerLoopAnalyses(loop_analyses);
    builder.crossRegisterProxies(loop_analyses, function_analyses, component_analyses, module_analyses);

    llvm::FunctionPassManager simplify;
    simplify.addPass(llvm::PromotePass());
    simplify.addPass(llvm::SimplifyCFGPass());
    llvm::ModulePassManager prepare;
    prepare.addPass(llvm::InternalizePass([](const llvm::GlobalValue& value) { return value.getName() == "_start"; }));
    prepare.addPass(llvm::createModuleToFunctionPassAdaptor(std::move(simplify)));
    prepare.run(module, module_analyses);
    ResolveFunctionChoices(module);
    module_analyses.clear();
    llvm::ModulePassManager flatten;
    flatten.addPass(llvm::AlwaysInlinerPass(false));
    flatten.addPass(llvm::GlobalDCEPass());
    flatten.run(module, module_analyses);
    if (auto* const entry{module.getFunction("_start")}) {
        PromotePrivateScalars(module, *entry);
    }
    module_analyses.clear();
    llvm::ModulePassManager passes;
    passes.addPass(builder.buildPerModuleDefaultPipeline(llvm::OptimizationLevel::O1));
    passes.run(module, module_analyses);
}

}  // namespace

llvm::Expected<LoweredThread> LowerThread(
    const tt::lint::Context& context,
    const std::vector<std::string>& include_directories,
    const std::vector<std::pair<std::string, std::string>>& replacements) {
    auto compiler{tt::lint::FindSfpiCompiler(context.command())};
    if (!compiler) {
        return compiler.takeError();
    }
    const auto file_system{llvm::vfs::getRealFileSystem()};
    auto toolchain{tt::lint::SfpiToolchain::OpenForCompiler(*compiler, ProfileFor(context.command()), *file_system)};
    if (!toolchain) {
        return toolchain.takeError();
    }
    auto translated{tt::lint::TranslateSfpiCommand(context, *toolchain)};
    if (!translated) {
        return translated.takeError();
    }

    auto command{translated->command};
    std::erase(command.arguments, "-fsyntax-only");
    std::vector<std::string> extra;
    for (const auto& directory : include_directories) {
        extra.push_back("-I" + directory);
    }
    extra.insert(
        extra.end(),
        {"-O1", "-Xclang", "-disable-llvm-passes", "-gline-tables-only", "-gcolumn-info", "-emit-llvm", "-c", "-w"});
    command.arguments.insert(command.arguments.begin() + 1, extra.begin(), extra.end());
    command.arguments.insert(command.arguments.end(), kDeviceDialectOptions.begin(), kDeviceDialectOptions.end());

    std::vector<tt::lint::FileOverlay> overlays{toolchain->overlays().begin(), toolchain->overlays().end()};
    for (auto& [path, contents] : overlays) {
        constexpr std::string_view kDialectGuard{"#if __cplusplus >= 202002L"};
        if (const auto position{contents.find(kDialectGuard)}; position != std::string::npos) {
            contents.replace(position, kDialectGuard.size(), "#if defined(__clang__)");
        }
    }
    for (const auto& [original, replacement] : replacements) {
        auto contents{llvm::MemoryBuffer::getFile(replacement)};
        if (!contents) {
            return llvm::createStringError(contents.getError(), "cannot read '%s'", replacement.c_str());
        }
        overlays.push_back({original, (*contents)->getBuffer().str()});
    }

    LoweredThread result;
    result.context = std::make_unique<llvm::LLVMContext>();
    ModuleFactory factory{*result.context, result.module};
    const auto parse_start{FencedNow()};
    if (auto error{tt::lint::RunClangTool(command, overlays, factory)}) {
        return std::move(error);
    }
    if (!result.module) {
        return llvm::createStringError("Clang produced no module for '%s'", command.source_file.c_str());
    }
    result.parse_seconds = Since(parse_start);
    const auto optimize_start{FencedNow()};
    InlineEverything(*result.module);
    result.optimize_seconds = Since(optimize_start);
    return result;
}

}  // namespace ttc
