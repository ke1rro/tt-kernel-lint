#include "ttkl/contract/kernel_lowering.hpp"

#include "../error_util.hpp"
#include "device_dialect.hpp"
#include "stopwatch.hpp"

#include <array>
#include <string_view>
#include <utility>
#include <vector>

#include "clang/CodeGen/CodeGenAction.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/Demangle/Demangle.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Operator.h"
#include "llvm/IR/ReplaceConstant.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Transforms/IPO/AlwaysInliner.h"
#include "llvm/Transforms/IPO/GlobalDCE.h"
#include "llvm/Transforms/IPO/Internalize.h"
#include "llvm/Transforms/Scalar/SimplifyCFG.h"
#include "llvm/Transforms/Utils/CallPromotionUtils.h"
#include "llvm/Transforms/Utils/Mem2Reg.h"

#include "ttkl/contract/hook.hpp"
#include "ttkl/frontend.hpp"
#include "ttkl/sfpi_toolchain.hpp"
#include "ttkl/translator.hpp"

namespace tt::lint::contract {
namespace {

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

void DescribeDeviceCalls(llvm::Module& module) {
    const auto effects{llvm::MemoryEffects::inaccessibleMemOnly()};
    for (auto& function : module) {
        if (function.isDeclaration() &&
            llvm::demangle(function.getName()).find("ttkl::marker::") != std::string::npos) {
            function.setMemoryEffects(effects);
            function.addFnAttr(llvm::Attribute::WillReturn);
            function.setDoesNotThrow();
            function.addFnAttr(llvm::Attribute::NoMerge);
        }
        for (auto& block : function) {
            for (auto& instruction : block) {
                auto* const call{llvm::dyn_cast<llvm::CallInst>(&instruction)};
                if (call == nullptr || !call->isInlineAsm()) {
                    continue;
                }
                call->addFnAttr(llvm::Attribute::NoMerge);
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

bool IsPlainAccess(
    const llvm::User& user, const llvm::Value& address, const llvm::Type& scalar, const llvm::Function& entry) {
    if (const auto* const element{llvm::dyn_cast<llvm::GEPOperator>(&user)}) {
        return element->getPointerOperand() == &address &&
               llvm::all_of(element->users(), [&](const auto* const access) {
                   return !llvm::isa<llvm::GEPOperator>(access) && IsPlainAccess(*access, *element, scalar, entry);
               });
    }
    if (const auto* const load{llvm::dyn_cast<llvm::LoadInst>(&user)}) {
        return load->getFunction() == &entry && !load->isVolatile() && load->getType() == &scalar;
    }
    const auto* const store{llvm::dyn_cast<llvm::StoreInst>(&user)};
    return store != nullptr && store->getFunction() == &entry && !store->isVolatile() &&
           store->getPointerOperand() == &address && store->getValueOperand() != &address &&
           store->getValueOperand()->getType() == &scalar;
}

void PromotePrivateVariables(llvm::Module& module, llvm::Function& entry) {
    std::vector<llvm::GlobalVariable*> promoted;
    for (auto& variable : module.globals()) {
        const auto* scalar{variable.getValueType()};
        if (const auto* const array{llvm::dyn_cast<llvm::ArrayType>(scalar)}) {
            scalar = array->getElementType();
        }
        if (variable.hasLocalLinkage() && variable.hasInitializer() && !variable.isConstant() &&
            scalar->isSingleValueType() && llvm::all_of(variable.users(), [&](const llvm::User* const user) {
                return IsPlainAccess(*user, variable, *scalar, entry);
            })) {
            promoted.push_back(&variable);
        }
    }
    llvm::IRBuilder<> builder{&entry.getEntryBlock(), entry.getEntryBlock().getFirstInsertionPt()};
    for (auto* const variable : promoted) {
        llvm::convertUsersOfConstantsToInstructions({variable});
        auto* const local{builder.CreateAlloca(variable->getValueType())};
        builder.CreateStore(variable->getInitializer(), local);
        variable->replaceAllUsesWith(local);
        variable->eraseFromParent();
    }
}

void InlineEverything(llvm::Module& module) {
    DescribeDeviceCalls(module);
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
    tuning.LoopUnrolling = true;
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
    for (auto remaining{module.size() + 1}; module.size() < remaining;) {
        remaining = module.size();
        flatten.run(module, module_analyses);
    }
    if (auto* const entry{module.getFunction("_start")}) {
        PromotePrivateVariables(module, *entry);
    }
    module_analyses.clear();
    llvm::ModulePassManager passes;
    passes.addPass(builder.buildPerModuleDefaultPipeline(llvm::OptimizationLevel::O1));
    passes.run(module, module_analyses);
}

void AssumeAssertions(llvm::Module& module) {
    for (auto& function : module) {
        for (auto& block : function) {
            for (auto& instruction : llvm::make_early_inc_range(block)) {
                const auto* const call{llvm::dyn_cast<llvm::CallInst>(&instruction)};
                if (call != nullptr && IsAssertion(*call) && !llvm::isa<llvm::Constant>(call->getArgOperand(0))) {
                    llvm::IRBuilder<>{instruction.getNextNode()}.CreateAssumption(call->getArgOperand(0));
                }
            }
        }
    }
}

}  // namespace

llvm::Expected<LoweredThread> LowerThread(const Context& context, const std::span<const FileOverlay> headers) {
    auto compiler{FindSfpiCompiler(context.command())};
    if (!compiler) {
        return compiler.takeError();
    }
    const auto file_system{llvm::vfs::getRealFileSystem()};
    auto toolchain{SfpiToolchain::OpenForCompiler(*compiler, SfpiProfileFor(context.command()), *file_system)};
    if (!toolchain) {
        return toolchain.takeError();
    }
    auto translated{TranslateSfpiCommand(context, *toolchain)};
    if (!translated) {
        return translated.takeError();
    }

    auto command{translated->command};
    std::erase(command.arguments, "-fsyntax-only");
    constexpr auto kLoweringOptions{std::to_array<std::string_view>(
        {"-O1", "-Xclang", "-disable-llvm-passes", "-gline-tables-only", "-gcolumn-info", "-emit-llvm", "-c", "-w"})};
    command.arguments.insert(command.arguments.begin() + 1, kLoweringOptions.begin(), kLoweringOptions.end());
    command.arguments.insert(command.arguments.end(), kDeviceDialectOptions.begin(), kDeviceDialectOptions.end());

    std::vector<FileOverlay> overlays{toolchain->overlays().begin(), toolchain->overlays().end()};
    for (auto& [path, contents] : overlays) {
        constexpr std::string_view kDialectGuard{"#if __cplusplus >= 202002L"};
        if (const auto position{contents.find(kDialectGuard)}; position != std::string::npos) {
            contents.replace(position, kDialectGuard.size(), "#if defined(__clang__)");
        }
    }
    overlays.insert(overlays.end(), headers.begin(), headers.end());

    LoweredThread result;
    result.context = std::make_unique<llvm::LLVMContext>();
    ModuleFactory factory{*result.context, result.module};
    const Stopwatch parsing;
    if (auto error{RunClangTool(command, overlays, factory)}) {
        return std::move(error);
    }
    const auto* const entry{result.module ? result.module->getFunction("_start") : nullptr};
    if (entry == nullptr || entry->isDeclaration()) {
        return MakeError("'{0}' does not define _start", command.source_file);
    }
    result.parse_seconds = parsing.Seconds();
    const Stopwatch optimizing;
    InlineEverything(*result.module);
    AssumeAssertions(*result.module);
    result.optimize_seconds = optimizing.Seconds();
    return result;
}

}  // namespace tt::lint::contract
