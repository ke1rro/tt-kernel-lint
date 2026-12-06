#pragma once

#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/ASTMatchers/ASTMatchFinder.h"

namespace tt::lint {

class LoweringManager;

/** Lowers kernel_main and the definitions reachable through direct calls. */
class InitializationChecker final : public clang::ast_matchers::MatchFinder::MatchCallback {
    LoweringManager& lowering_manager_;

    void build_program(const clang::FunctionDecl& root, clang::ASTContext& context);

public:
    explicit InitializationChecker(LoweringManager& lowering_manager) : lowering_manager_{lowering_manager} {}

    void run(const clang::ast_matchers::MatchFinder::MatchResult& result) override;
};

}  // namespace tt::lint
