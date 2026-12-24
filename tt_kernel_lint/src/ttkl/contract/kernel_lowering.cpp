#include "ttkl/contract/kernel_lowering.hpp"

#include "../error_util.hpp"
#include "call_frame.hpp"
#include "device_dialect.hpp"
#include "stopwatch.hpp"

#include <algorithm>
#include <array>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "clang/CodeGen/CodeGenAction.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Lex/Lexer.h"
#include "clang/Lex/PPCallbacks.h"
#include "clang/Lex/Preprocessor.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/Demangle/Demangle.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Operator.h"
#include "llvm/IR/PatternMatch.h"
#include "llvm/IR/ReplaceConstant.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Transforms/IPO/AlwaysInliner.h"
#include "llvm/Transforms/IPO/GlobalDCE.h"
#include "llvm/Transforms/IPO/Internalize.h"
#include "llvm/Transforms/InstCombine/InstCombine.h"
#include "llvm/Transforms/Scalar/EarlyCSE.h"
#include "llvm/Transforms/Scalar/SimplifyCFG.h"
#include "llvm/Transforms/Utils/CallPromotionUtils.h"
#include "llvm/Transforms/Utils/Mem2Reg.h"

#include "ttkl/contract/hook.hpp"
#include "ttkl/frontend.hpp"
#include "ttkl/sfpi_toolchain.hpp"
#include "ttkl/translator.hpp"

namespace tt::lint::contract {
namespace {

struct SourceLines {
    std::string file;
    unsigned first{0};
    unsigned last{0};
};

class HiddenMathFinder final : public clang::PPCallbacks {
    const clang::SourceManager& sources_;
    const clang::LangOptions& language_;
    std::vector<SourceLines>& hidden_;
    std::set<std::pair<clang::FileID, unsigned>> thread_conditions_;
    std::set<std::pair<clang::FileID, unsigned>> math_directives_;

    [[nodiscard]] std::pair<clang::FileID, unsigned> LineOf(const clang::SourceLocation location) const {
        const auto place{sources_.getExpansionLoc(location)};
        return {sources_.getFileID(place), sources_.getExpansionLineNumber(place)};
    }

    void AddCondition(
        const clang::SourceLocation location,
        const clang::SourceLocation first,
        const llvm::StringRef condition,
        const bool is_negated) {
        if (condition.contains("TRISC") || condition.contains("CHLKC_")) {
            thread_conditions_.insert(LineOf(first));
            if (is_negated || condition.contains('!') || condition.contains("MATH") ||
                condition.contains("COMPILE_FOR_TRISC")) {
                math_directives_.insert(LineOf(location));
            }
        }
    }

    [[nodiscard]] llvm::StringRef TextOf(const clang::SourceRange range) const {
        return clang::Lexer::getSourceText(clang::CharSourceRange::getTokenRange(range), sources_, language_);
    }

public:
    HiddenMathFinder(
        const clang::SourceManager& sources, const clang::LangOptions& language, std::vector<SourceLines>& hidden) :
        sources_(sources), language_(language), hidden_(hidden) {}

    void If(const clang::SourceLocation location, const clang::SourceRange condition, ConditionValueKind) override {
        AddCondition(location, location, TextOf(condition), false);
    }
    void Elif(
        const clang::SourceLocation location,
        const clang::SourceRange condition,
        ConditionValueKind,
        const clang::SourceLocation first) override {
        AddCondition(location, first, TextOf(condition), false);
    }
    void Ifdef(const clang::SourceLocation location, const clang::Token& name, const clang::MacroDefinition&) override {
        AddCondition(location, location, name.getIdentifierInfo()->getName(), false);
    }
    void Ifndef(
        const clang::SourceLocation location, const clang::Token& name, const clang::MacroDefinition&) override {
        AddCondition(location, location, name.getIdentifierInfo()->getName(), true);
    }
    void Else(const clang::SourceLocation location, const clang::SourceLocation first) override {
        if (thread_conditions_.contains(LineOf(first))) {
            math_directives_.insert(LineOf(location));
        }
    }
    void SourceRangeSkipped(const clang::SourceRange range, clang::SourceLocation) override {
        const auto begin{LineOf(range.getBegin())};
        const auto end{LineOf(range.getEnd())};
        const auto directive{math_directives_.lower_bound(begin)};
        const llvm::StringRef file{sources_.getPresumedLoc(range.getBegin()).getFilename()};
        if (directive != math_directives_.end() && *directive < end && !IsLibraryFile(file)) {
            hidden_.push_back({file.str(), begin.second, end.second});
        }
    }
};

class ModuleFactory final : public clang::tooling::FrontendActionFactory {
    llvm::LLVMContext& context_;
    std::unique_ptr<llvm::Module>& module_;
    std::vector<SourceLines>& hidden_math_;

    class Action final : public clang::EmitLLVMOnlyAction {
        std::unique_ptr<llvm::Module>& module_;
        std::vector<SourceLines>& hidden_math_;

    public:
        Action(
            llvm::LLVMContext& context, std::unique_ptr<llvm::Module>& module, std::vector<SourceLines>& hidden_math) :
            clang::EmitLLVMOnlyAction(&context), module_(module), hidden_math_(hidden_math) {}
        bool BeginSourceFileAction(clang::CompilerInstance& compiler) override {
            compiler.getPreprocessor().addPPCallbacks(
                std::make_unique<HiddenMathFinder>(compiler.getSourceManager(), compiler.getLangOpts(), hidden_math_));
            return clang::EmitLLVMOnlyAction::BeginSourceFileAction(compiler);
        }
        void EndSourceFileAction() override {
            clang::EmitLLVMOnlyAction::EndSourceFileAction();
            module_ = takeModule();
        }
    };

public:
    ModuleFactory(
        llvm::LLVMContext& context, std::unique_ptr<llvm::Module>& module, std::vector<SourceLines>& hidden_math) :
        context_(context), module_(module), hidden_math_(hidden_math) {}
    std::unique_ptr<clang::FrontendAction> create() override {
        return std::make_unique<Action>(context_, module_, hidden_math_);
    }
};

bool Contains(const llvm::Function& function, const SourceLines& lines) {
    const auto* const program{function.getSubprogram()};
    if (program == nullptr || program->getLine() > lines.first ||
        !llvm::StringRef{lines.file}.ends_with(program->getFilename())) {
        return false;
    }
    return llvm::any_of(function, [&](const llvm::BasicBlock& block) {
        return llvm::any_of(block, [&](const llvm::Instruction& instruction) {
            const auto& place{instruction.getDebugLoc()};
            return place && place.getLine() >= lines.last;
        });
    });
}

void ReportHiddenMath(llvm::Module& module, const std::vector<SourceLines>& hidden) {
    const auto report{llvm::find_if(module, [](const llvm::Function& function) {
        return !function.isDeclaration() &&
               llvm::StringRef{llvm::demangle(function.getName())}.contains("llk::san::math_runs<false>");
    })};
    if (report == module.end()) {
        return;
    }
    for (auto& function : module) {
        if (llvm::none_of(hidden, [&](const SourceLines& lines) { return Contains(function, lines); })) {
            continue;
        }
        std::vector<llvm::Instruction*> places;
        for (auto& block : function) {
            for (auto& instruction : block) {
                if (llvm::isa<llvm::CallInst, llvm::ReturnInst>(instruction) && instruction.getDebugLoc()) {
                    places.push_back(&instruction);
                }
            }
        }
        for (auto* const place : places) {
            llvm::IRBuilder<>{place}.CreateCall(&*report);
        }
    }
}

void MergeNestedMasks(llvm::Module& module) {
    using namespace llvm::PatternMatch;
    for (auto& function : module) {
        for (auto& block : function) {
            for (auto& instruction : llvm::make_early_inc_range(block)) {
                llvm::Value* source{nullptr};
                const llvm::APInt* mask{nullptr};
                if (!match(&instruction, m_And(m_Value(source), m_APInt(mask)))) {
                    continue;
                }
                auto bits{*mask};
                auto* root{source};
                for (;;) {
                    llvm::Value* inner{nullptr};
                    const llvm::APInt* inner_mask{nullptr};
                    if (match(root, m_ZExt(m_Value(inner)))) {
                        bits = bits.trunc(inner->getType()->getScalarSizeInBits());
                    } else if (match(root, m_And(m_Value(inner), m_APInt(inner_mask)))) {
                        bits &= *inner_mask;
                    } else {
                        break;
                    }
                    root = inner;
                }
                if (root != source) {
                    llvm::IRBuilder<> builder{&instruction};
                    auto* const masked{builder.CreateAnd(root, llvm::ConstantInt::get(root->getType(), bits))};
                    instruction.replaceAllUsesWith(builder.CreateZExt(masked, instruction.getType()));
                    instruction.eraseFromParent();
                }
            }
        }
    }
}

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
    MergeNestedMasks(module);
    module_analyses.clear();
    llvm::FunctionPassManager merge;
    merge.addPass(llvm::EarlyCSEPass());
    merge.addPass(llvm::InstCombinePass());
    merge.addPass(llvm::EarlyCSEPass());
    llvm::ModulePassManager finish;
    finish.addPass(llvm::createModuleToFunctionPassAdaptor(std::move(merge)));
    finish.run(module, module_analyses);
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
    std::vector<SourceLines> hidden_math;
    ModuleFactory factory{*result.context, result.module, hidden_math};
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
    if (context.kernel().role == ThreadRole::kPack) {
        ReportHiddenMath(*result.module, hidden_math);
    }
    InlineEverything(*result.module);
    AssumeAssertions(*result.module);
    result.optimize_seconds = optimizing.Seconds();
    return result;
}

}  // namespace tt::lint::contract
