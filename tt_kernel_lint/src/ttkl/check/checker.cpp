#include "ttkl/check/checker.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclBase.h"
#include "clang/AST/Expr.h"
#include "clang/Analysis/CFG.h"
#include "clang/Basic/SourceLocation.h"
#include "clang/Basic/SourceManager.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Casting.h"

#include "ttkl/analysis/lowering_manager.hpp"
#include "ttkl/analysis/program.hpp"

namespace tt::lint {
namespace {

static_assert(
    std::is_same_v<decltype(std::declval<const clang::CFGBlock&>().getBlockID()), BlockId>,
    "BlockId must be the type clang::CFGBlock ids have");

// The public compute API is declared under this directory, in namespace ckernel. Only its functions count as
// initializers and operations, so a kernel function that happens to share a name does not.
// NOTE: I think there should be a better way of storing those rules of what we consider part of tt lib and what's not
constexpr std::string_view kComputeApiDirectory{"tt_metal/hw/inc/api/compute/"};

constexpr std::string_view kApiNamespace{"ckernel"};

// Device code below the kernel: the compute API itself, LLK and firmware. The analysis follows calls into it, because
// API functions such as copy_tile_init and sdpa_tail_ms_reduce run initializers themselves.
constexpr auto kImplementationDirectories = std::to_array<std::string_view>({"tt_metal/hw/", "tt_metal/tt-llk/"});

[[nodiscard]] std::string GetLocationString(
    const clang::SourceManager& source_manager, clang::SourceLocation location) {
    location = source_manager.getExpansionLoc(location);
    const clang::PresumedLoc presumed{source_manager.getPresumedLoc(location)};
    if (presumed.isInvalid() || presumed.getFilename() == nullptr) {
        return "<invalid>";
    }
    return std::string(presumed.getFilename()) + ":" + std::to_string(presumed.getLine()) + ":" +
           std::to_string(presumed.getColumn());
}

[[nodiscard]] llvm::StringRef FileOf(const clang::SourceManager& source_manager, const clang::Decl& declaration) {
    return source_manager.getFilename(source_manager.getExpansionLoc(declaration.getLocation()));
}

[[nodiscard]] bool IsComputeApi(const clang::FunctionDecl& function, const clang::SourceManager& source_manager) {
    const auto* name_space{llvm::dyn_cast<clang::NamespaceDecl>(function.getDeclContext()->getRedeclContext())};
    if (name_space == nullptr || name_space->getName() != llvm::StringRef{kApiNamespace} ||
        !name_space->getDeclContext()->getRedeclContext()->isTranslationUnit()) {
        return false;
    }
    return FileOf(source_manager, *function.getCanonicalDecl()).contains(kComputeApiDirectory);
}

[[nodiscard]] bool IsImplementation(const clang::FunctionDecl& function, const clang::SourceManager& source_manager) {
    const llvm::StringRef file{FileOf(source_manager, function)};
    return std::any_of(
        kImplementationDirectories.begin(), kImplementationDirectories.end(), [file](std::string_view directory) {
            return file.contains(directory);
        });
}

}  // namespace

void InitializationChecker::build_program(const clang::FunctionDecl& root, clang::ASTContext& context) {
    Program& program{lowering_manager_.program_};
    const clang::SourceManager& source_manager{context.getSourceManager()};
    const auto root_id{static_cast<ProcedureId>(program.procedures.size())};
    std::unordered_map<const clang::FunctionDecl*, ProcedureId> procedures{{&root, root_id}};
    std::vector<const clang::FunctionDecl*> worklist{&root};
    program.procedures.emplace_back();

    while (!worklist.empty()) {
        const clang::FunctionDecl* function{worklist.back()};
        worklist.pop_back();
        Procedure procedure;
        procedure.name = function->getNameAsString();
        procedure.is_implementation = IsImplementation(*function, source_manager);

        const std::unique_ptr<clang::CFG> cfg{
            clang::CFG::buildCFG(function, function->getBody(), &context, clang::CFG::BuildOptions())};
        if (!cfg) {
            // An empty entry and exit block preserves the incoming facts.
            procedure.blocks.resize(1);
            program.procedures[procedures.at(function)] = std::move(procedure);
            continue;
        }

        procedure.entry = cfg->getEntry().getBlockID();
        procedure.exit = cfg->getExit().getBlockID();
        procedure.blocks.resize(cfg->getNumBlockIDs());

        for (const clang::CFGBlock* block : *cfg) {
            Block& lowered{procedure.blocks.at(block->getBlockID())};
            for (const clang::CFGElement& element : *block) {
                const std::optional<clang::CFGStmt> statement{element.getAs<clang::CFGStmt>()};
                if (!statement) {
                    continue;
                }
                const auto* call{llvm::dyn_cast<clang::CallExpr>(statement->getStmt())};
                const clang::FunctionDecl* callee{call == nullptr ? nullptr : call->getDirectCallee()};
                if (callee == nullptr) {
                    continue;
                }

                const auto site{static_cast<AnchorId>(program.anchors.size())};
                auto event{program.events.end()};
                if (IsComputeApi(*callee, source_manager)) {
                    const std::string name{callee->getNameAsString()};
                    event =
                        std::find_if(program.events.begin(), program.events.end(), [&name](const EventSemantics& item) {
                            return item.name == name;
                        });
                }

                if (event != program.events.end()) {
                    lowered.nodes.emplace_back(EventNode{static_cast<EventId>(event - program.events.begin()), site});
                } else {
                    const clang::FunctionDecl* definition{callee->getDefinition()};
                    if (definition == nullptr || definition->isInvalidDecl() || !definition->hasBody() ||
                        definition->isImplicit() || source_manager.isInSystemHeader(definition->getLocation())) {
                        continue;
                    }
                    const auto [entry, inserted]{
                        procedures.try_emplace(definition, static_cast<ProcedureId>(program.procedures.size()))};
                    if (inserted) {
                        worklist.push_back(definition);
                        program.procedures.emplace_back();
                    }
                    lowered.nodes.emplace_back(CallNode{entry->second, site});
                }
                program.anchors.push_back(GetLocationString(source_manager, call->getBeginLoc()));
            }
            for (const clang::CFGBlock* predecessor : block->preds()) {
                if (predecessor != nullptr) {
                    lowered.predecessors.push_back(predecessor->getBlockID());
                }
            }
        }
        program.procedures[procedures.at(function)] = std::move(procedure);
    }

    lowering_manager_.roots_.push_back(root_id);
}

void InitializationChecker::run(const clang::ast_matchers::MatchFinder::MatchResult& result) {
    const auto* function{result.Nodes.getNodeAs<clang::FunctionDecl>("function")};
    if (function == nullptr || function->isInvalidDecl() || !function->hasBody() || result.Context == nullptr) {
        return;
    }

    build_program(*function, *result.Context);
}

}  // namespace tt::lint
