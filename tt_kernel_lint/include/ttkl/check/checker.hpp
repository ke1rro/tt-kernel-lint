#pragma once

#include <string>
#include <vector>

#include "clang/ASTMatchers/ASTMatchFinder.h"

namespace tt::lint {

class LoweringManager;

/** One operation with a missing initializer. */
struct InitializationFinding {
    std::string operation;
    std::string initializer;
    std::string call_site;
    // Initializers that may be active at the call; "none" when no initializer ran on some path.
    std::vector<std::string> active_initializers;
};

/**
 * Collects direct calls from kernel_main and from every function reachable from
 * it, then checks that each known operation has its initializer on every path.
 */
class InitializationChecker final : public clang::ast_matchers::MatchFinder::MatchCallback {
    [[maybe_unused]] LoweringManager& lowering_manager_;
    std::vector<InitializationFinding> findings_;
    std::vector<std::string> errors_;

public:
    explicit InitializationChecker(LoweringManager& lowering_manager) : lowering_manager_{lowering_manager} {}

    void run(const clang::ast_matchers::MatchFinder::MatchResult& result) override;

    [[nodiscard]] const std::vector<InitializationFinding>& findings() const noexcept { return findings_; }

    /** Analyses that could not complete, so their findings are not reliable. */
    [[nodiscard]] const std::vector<std::string>& errors() const noexcept { return errors_; }
};

}  // namespace tt::lint
