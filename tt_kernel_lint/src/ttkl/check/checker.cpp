#include "ttkl/check/checker.hpp"

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/Expr.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/TemplateBase.h"
#include "clang/AST/Type.h"
#include "clang/Analysis/Analyses/ExprMutationAnalyzer.h"
#include "clang/Analysis/Analyses/PostOrderCFGView.h"
#include "clang/Analysis/CFG.h"
#include "clang/Basic/SourceLocation.h"
#include "clang/Basic/SourceManager.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/analysis/fact_space.hpp"
#include "ttkl/analysis/kernel_api_lowering.hpp"
#include "ttkl/analysis/program.hpp"
#include "ttkl/analysis/solver.hpp"
#include "ttkl/compilation_ctx.hpp"
#include "ttkl/kernel_api/common.hpp"
#include "ttkl/kernel_api/rule.hpp"
#include "ttkl/kernel_api/rules_db.hpp"
#include "error_util.hpp"

namespace tt::lint {

namespace {

[[nodiscard]] llvm::StringRef Identifier(const clang::FunctionDecl& function) {
    const auto* const identifier{function.getIdentifier()};
    return identifier ? identifier->getName() : llvm::StringRef{};
}

[[nodiscard]] llvm::StringRef FileOf(const clang::SourceManager& sources, const clang::Decl& declaration) {
    return sources.getFilename(sources.getExpansionLoc(declaration.getLocation()));
}

[[nodiscard]] bool IsComputeApi(const clang::FunctionDecl& function, const clang::SourceManager& sources) {
    const auto* const ns{llvm::dyn_cast<clang::NamespaceDecl>(function.getDeclContext()->getRedeclContext())};
    return ns && ns->getName() == "ckernel" && ns->getDeclContext()->getRedeclContext()->isTranslationUnit() &&
           FileOf(sources, *function.getCanonicalDecl()).contains("tt_metal/hw/inc/api/compute/");
}

[[nodiscard]] const clang::FunctionDecl* ResolveCallee(const clang::CallExpr& call, const clang::FunctionDecl& caller) {
    if (const auto* const direct{call.getDirectCallee()}) {
        return direct;
    }
    const auto* const pointer{llvm::dyn_cast_or_null<clang::VarDecl>(call.getCalleeDecl())};
    if (!pointer || !pointer->hasInit() || !pointer->getType()->isFunctionPointerType() ||
        pointer->getType().isVolatileQualified()) {
        return nullptr;
    }
    if (!pointer->getType().isConstQualified() &&
        (!pointer->hasLocalStorage() || pointer->getDeclContext() != &caller ||
         clang::ExprMutationAnalyzer(*caller.getBody(), caller.getASTContext()).isMutated(pointer))) {
        return nullptr;
    }
    return llvm::dyn_cast_or_null<clang::FunctionDecl>(pointer->getInit()->getReferencedDeclOfCallee());
}

[[nodiscard]] const clang::FunctionDecl* EntryDefinition(const clang::FunctionDecl& function) {
    if (function.isInvalidDecl() || function.isVariadic() || function.getNumParams() != 0 ||
        !function.getReturnType()->isVoidType() || function.isDependentContext() ||
        llvm::isa<clang::CXXMethodDecl>(function)) {
        return nullptr;
    }
    return function.getDefinition();
}

[[nodiscard]] llvm::Expected<const clang::FunctionDecl*> FindEntry(
    clang::ASTContext& context, const ThreadKind thread) {
    llvm::StringRef role_entry;
    switch (thread) {
        case ThreadKind::kUnpack: role_entry = "unpack_main"; break;
        case ThreadKind::kMath: role_entry = "math_main"; break;
        case ThreadKind::kPack: role_entry = "pack_main"; break;
        default: return MakeError("expected a single compute thread");
    }
    const auto lookup = [&context](const llvm::StringRef name) {
        return context.getTranslationUnitDecl()->lookup(&context.Idents.get(name));
    };
    const clang::FunctionDecl* entry{nullptr};
    bool has_wrapper{false};
    for (const clang::NamedDecl* const declaration : lookup("run_kernel")) {
        const auto* const wrapper{llvm::dyn_cast<clang::FunctionDecl>(declaration)};
        if (!wrapper || wrapper->getNumParams() != 0 || !wrapper->isThisDeclarationADefinition() ||
            wrapper->isDependentContext()) {
            continue;
        }
        has_wrapper = true;
        const auto cfg{clang::CFG::buildCFG(wrapper, wrapper->getBody(), &context, {})};
        if (!cfg) {
            return MakeError("could not build the run_kernel CFG");
        }
        clang::PostOrderCFGView::CFGBlockSet visited{cfg.get()};
        for (const auto* const block : llvm::post_order_ext<const clang::CFG*>(cfg.get(), visited)) {
            for (const auto& element : *block) {
                const auto statement{element.getAs<clang::CFGStmt>()};
                const auto* const call{statement ? llvm::dyn_cast<clang::CallExpr>(statement->getStmt()) : nullptr};
                const auto* const callee{call ? ResolveCallee(*call, *wrapper) : nullptr};
                if (!callee || (Identifier(*callee) != "kernel_main" && Identifier(*callee) != role_entry)) {
                    continue;
                }
                const auto* const definition{EntryDefinition(*callee)};
                if (!definition) {
                    return MakeError("run_kernel calls an undefined or invalid entry '{0}'", Identifier(*callee));
                }
                if (entry && entry != definition) {
                    return MakeError("ambiguous compute kernel entry in run_kernel");
                }
                entry = definition;
            }
        }
    }
    if (!has_wrapper) {
        for (const llvm::StringRef name : {llvm::StringRef{"kernel_main"}, role_entry}) {
            for (const clang::NamedDecl* const declaration : lookup(name)) {
                const auto* const function{llvm::dyn_cast<clang::FunctionDecl>(declaration)};
                const auto* const definition{function ? EntryDefinition(*function) : nullptr};
                if (!definition) {
                    continue;
                }
                if (entry && entry != definition) {
                    return MakeError("ambiguous compute kernel entry without run_kernel");
                }
                entry = definition;
            }
        }
    }
    if (!entry) {
        return MakeError("missing compute kernel entry (expected kernel_main or {0})", role_entry);
    }
    return entry;
}

[[nodiscard]] llvm::StringRef TemplateValue(const clang::FunctionDecl& callee, const unsigned index) {
    const auto* const arguments{callee.getTemplateSpecializationArgs()};
    if (!arguments || index >= arguments->size()) {
        return {};
    }
    const auto& argument{arguments->get(index)};
    if (argument.getKind() != clang::TemplateArgument::Integral) {
        return {};
    }
    const auto& value{argument.getAsIntegral()};
    if (argument.getIntegralType()->isBooleanType()) {
        return value.isZero() ? "false" : "true";
    }
    if (const auto* const type{argument.getIntegralType()->getAs<clang::EnumType>()}) {
        for (const auto* const enumerator : type->getDecl()->enumerators()) {
            if (enumerator->getInitVal() == value) {
                return enumerator->getName();
            }
        }
    }
    return {};
}

[[nodiscard]] llvm::Expected<std::optional<InstructionId>> ResolveInstruction(
    const clang::FunctionDecl& callee, const Instruction& instruction, const ThreadKind thread) {
    if (!instruction.RunsOnThread(thread)) {
        return std::nullopt;
    }
    if (!instruction.SupportsArch(ArchMask::kWormhole)) {
        return MakeError("instruction '{0}' is unavailable on Wormhole", instruction.name);
    }
    for (const auto& binding : instruction.targs) {
        if (!llvm::any_of(binding.cases, [thread](const TemplateCase& item) { return item.thread == thread; })) {
            continue;
        }
        const auto value{TemplateValue(callee, binding.index)};
        for (const auto& item : binding.cases) {
            if (item.thread == thread && item.value == std::string_view{value}) {
                return item.target;
            }
        }
        return MakeError("unknown template argument '{0}' for '{1}'", ToString(binding.role), instruction.name);
    }
    return static_cast<InstructionId>(&instruction - kInstructions.data());
}

[[nodiscard]] llvm::Error Lower(
    const clang::FunctionDecl& root,
    clang::ASTContext& context,
    const ApiFactSchema& schema,
    Program& program,
    std::vector<clang::SourceLocation>& locations) {
    const auto& sources{context.getSourceManager()};
    EventTranslator translator{schema, program};
    llvm::DenseMap<const clang::FunctionDecl*, ProcedureId> procedures;
    procedures.try_emplace(&root, 0);
    std::vector<const clang::FunctionDecl*> worklist{&root};
    program.procedures.emplace_back();

    clang::CFG::BuildOptions options;
    options.AddInitializers = true;
    options.AddCXXDefaultInitExprInCtors = true;
    options.AddCXXDefaultInitExprInAggregates = true;
    while (!worklist.empty()) {
        const auto* const function{worklist.back()};
        worklist.pop_back();
        Procedure procedure;
        procedure.name = function->getNameAsString();
        const auto file{FileOf(sources, *function)};
        procedure.is_implementation = file.contains("tt_metal/hw/") || file.contains("tt_metal/tt-llk/");
        const auto cfg{clang::CFG::buildCFG(function, function->getBody(), &context, options)};
        if (!cfg) {
            return MakeError("could not build CFG for '{0}'", procedure.name);
        }
        procedure.entry = cfg->getEntry().getBlockID();
        procedure.exit = cfg->getExit().getBlockID();
        procedure.blocks.resize(cfg->getNumBlockIDs());
        clang::PostOrderCFGView::CFGBlockSet visited{cfg.get()};
        for (const auto* const block : llvm::post_order_ext<const clang::CFG*>(cfg.get(), visited)) {
            Block& lowered{procedure.blocks[block->getBlockID()]};
            lowered.predecessors.reserve(block->pred_size());
            for (const clang::CFGBlock* const predecessor : block->preds()) {
                if (predecessor) {
                    lowered.predecessors.push_back(predecessor->getBlockID());
                }
            }
            for (const auto& element : *block) {
                const auto statement{element.getAs<clang::CFGStmt>()};
                if (!statement) {
                    continue;
                }
                const auto* const expression{statement->getStmt()};
                const clang::FunctionDecl* callee{nullptr};
                if (const auto* const call{llvm::dyn_cast<clang::CallExpr>(expression)}) {
                    callee = ResolveCallee(*call, *function);
                    if (!callee) {
                        return MakeError(
                            "{0}: incomplete analysis: unresolved indirect call in '{1}'",
                            sources.getExpansionLoc(expression->getBeginLoc()).printToString(sources),
                            procedure.name);
                    }
                } else if (const auto* const construction{llvm::dyn_cast<clang::CXXConstructExpr>(expression)}) {
                    if (construction->getConstructor()->isTrivial()) {
                        continue;
                    }
                    callee = construction->getConstructor();
                } else {
                    continue;
                }
                const auto site{static_cast<AnchorId>(locations.size())};
                const auto* const instruction{
                    IsComputeApi(*callee, sources) ? FindInstruction(Identifier(*callee)) : nullptr};
                if (instruction) {
                    auto resolved{ResolveInstruction(*callee, *instruction, schema.active_threads())};
                    if (!resolved) {
                        return MakeError(
                            "{0}: {1}",
                            sources.getExpansionLoc(expression->getBeginLoc()).printToString(sources),
                            llvm::toString(resolved.takeError()));
                    }
                    if (!*resolved) {
                        continue;
                    }
                    auto event{translator.GetOrAddResolvedEvent(**resolved)};
                    if (!event) {
                        return event.takeError();
                    }
                    lowered.nodes.emplace_back(EventNode{*event, site});
                    locations.push_back(expression->getBeginLoc());
                    continue;
                }
                const auto* const definition{callee->getDefinition()};
                if (!definition || definition->isInvalidDecl() || !definition->hasBody() ||
                    (definition->isImplicit() && !llvm::isa<clang::CXXConstructorDecl>(definition)) ||
                    sources.isInSystemHeader(definition->getLocation())) {
                    continue;
                }
                const auto [entry, inserted]{
                    procedures.try_emplace(definition, static_cast<ProcedureId>(program.procedures.size()))};
                if (inserted) {
                    worklist.push_back(definition);
                    program.procedures.emplace_back();
                }
                lowered.nodes.emplace_back(CallNode{entry->second, site});
                locations.push_back(expression->getBeginLoc());
            }
        }
        program.procedures[procedures.lookup(function)] = std::move(procedure);
    }
    return llvm::Error::success();
}

std::string FormatStates(const FactSpace& space, const FactSet& facts, const AttributeId attribute) {
    const std::vector<StateId> states{space.States(facts, attribute)};
    return llvm::join(
        llvm::map_range(
            states, [&space, attribute](const StateId state) { return space.state_name(attribute, state); }),
        ", ");
}

void ReportFinding(
    llvm::raw_ostream& output,
    const Program& program,
    const FactSpace& space,
    const KernelId& kernel,
    const Finding& finding) {
    const std::string_view severity{finding.severity == Severity::kDefinite ? "definite" : "possible"};
    const std::string_view operation{
        finding.event == kKernelExit ? std::string_view{"kernel exit"}
                                     : std::string_view{program.events.at(finding.event).name}};
    const std::string active{FormatStates(space, finding.active_states, finding.attribute)};
    const std::string rejected{FormatStates(space, finding.rejected_states, finding.attribute)};

    for (const SiteKey& site : finding.sites) {
        output << program.anchors[site.reported_site] << ": " << severity << " initializer violation: " << operation
               << " (" << space.attribute_name(finding.attribute) << ", active: " << active
               << ", rejected: " << rejected << ") in " << kernel.name;
        if (!kernel.variant.empty()) {
            output << "/" << kernel.variant;
        }
        output << " " << ThreadRoleName(kernel.role) << "\n";
    }
    if (finding.from_initial_state) {
        output << "note: rejected state can come from kernel entry\n";
    }
    for (const AnchorId origin : finding.origins) {
        output << program.anchors[origin] << ": note: origin of a rejected state\n";
    }
}

}  // namespace

llvm::Expected<KernelAnalysis> AnalyzeKernel(clang::ASTContext& context, const ApiFactSchema& schema) {
    if (context.getDiagnostics().hasErrorOccurred()) {
        return MakeError("Clang reported errors in this kernel");
    }
    auto root{FindEntry(context, schema.active_threads())};
    if (!root) {
        return root.takeError();
    }
    Program program;
    std::vector<clang::SourceLocation> locations;
    if (llvm::Error error{Lower(**root, context, schema, program, locations)}) {
        return std::move(error);
    }
    const auto exit_site{static_cast<AnchorId>(locations.size())};
    locations.push_back((*root)->getBody()->getEndLoc());
    program.anchors.resize(locations.size());
    auto solution{Solve(program, schema.space(), schema.MakeSolveOptions(0, exit_site))};
    if (!solution) {
        return solution.takeError();
    }
    const auto& sources{context.getSourceManager()};
    const auto save_location = [&](const AnchorId site) {
        auto& anchor{program.anchors[site]};
        if (anchor.empty()) {
            anchor = sources.getExpansionLoc(locations[site]).printToString(sources);
        }
    };
    for (const auto& finding : solution->findings) {
        for (const auto& site : finding.sites) {
            save_location(site.site);
            save_location(site.reported_site);
        }
        for (const AnchorId origin : finding.origins) {
            save_location(origin);
        }
    }
    return KernelAnalysis{std::move(program), std::move(*solution)};
}

void ReportFindings(
    llvm::raw_ostream& output, const KernelAnalysis& analysis, const FactSpace& space, const KernelId& kernel) {
    for (const auto& finding : analysis.solution.findings) {
        ReportFinding(output, analysis.program, space, kernel, finding);
    }
}

}  // namespace tt::lint
